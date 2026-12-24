#include "web_page.h"
#include <cstdlib>
#include <chrono>
#include "Connection.h"
#include "WebSocket.h"
#include "RedisClient.h"
#include "ChatRoom.h"
#include "Config.h"
#include <sys/epoll.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <nlohmann/json.hpp>
#include <fstream>
#include <set>
#include <algorithm>
#include <sstream>
#include <iomanip>
#include <unordered_map>
#include <memory>
#include <iostream>

using json = nlohmann::json;

const int MAX_EVENTS = 1024;
const int BACKLOG = 128;

#define LOG_INFO(msg) std::cout << "[" << get_timestamp() << "] INFO " << msg << std::endl
#define LOG_ERROR(msg) std::cerr << "[" << get_timestamp() << "] ERROR " << msg << std::endl

std::string get_timestamp() {
    auto now = std::chrono::system_clock::now();
    auto time = std::chrono::system_clock::to_time_t(now);
    std::stringstream ss;
    ss << std::put_time(std::localtime(&time), "%Y-%m-%d %H:%M:%S");
    return ss.str();
}

int set_nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags == -1) {
        perror("fcntl F_GETFL");
        return -1;
    }
    if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) == -1) {
        perror("fcntl F_SETFL");
        return -1;
    }
    return 0;
}

std::string get_http_response(const std::string& content, const std::string& content_type = "text/html") {
    std::ostringstream oss;
    oss << "HTTP/1.1 200 OK\r\n";
    oss << "Content-Type: " << content_type << "; charset=utf-8\r\n";
    oss << "Content-Length: " << content.size() << "\r\n";
    oss << "Connection: close\r\n";
    oss << "\r\n";
    oss << content;
    return oss.str();
}

size_t get_process_rss() {
    std::ifstream statm("/proc/self/statm");
    size_t size, resident;
    if (statm >> size >> resident) {
        return resident * 4096 / 1024;
    }
    return 0;
}

void close_connection(int fd, std::unordered_map<int, std::shared_ptr<Connection>>& connections,
                     ChatRoom& chat_room, int epoll_fd) {
    auto it = connections.find(fd);
    if (it != connections.end()) {
        auto& conn = it->second;
        chat_room.handle_disconnect(fd, [&connections, epoll_fd](int fd, const std::string& message) {
            auto it2 = connections.find(fd);
            if (it2 != connections.end()) {
                auto frame = encode_frame(message);
                if (it2->second->send_buf.size() + frame.size() > MAX_SEND_BUF_SIZE) return;
                it2->second->send_buf.insert(it2->second->send_buf.end(), frame.begin(), frame.end());
                struct epoll_event ev;
                ev.events = EPOLLIN | EPOLLOUT | EPOLLET;
                ev.data.fd = fd;
                epoll_ctl(epoll_fd, EPOLL_CTL_MOD, fd, &ev);
            }
        });
        conn->clear_buffers();
        close(fd);
        connections.erase(fd);
        LOG_INFO("Connection closed (fd: " + std::to_string(fd) + "), connections: " + std::to_string(connections.size()));
    }
}

int main(int argc, char* argv[]) {
    signal(SIGPIPE, SIG_IGN);

    Config config;
    if (argc > 1) {
        if (!load_config(argv[1], config)) {
            LOG_ERROR("Failed to load gateway config");
            return 1;
        }
    }

    LOG_INFO("Starting gateway server...");
    LOG_INFO("WebSocket port: " + std::to_string(config.port));
    LOG_INFO("Redis server: " + config.redis_host + ":" + std::to_string(config.redis_port));
    LOG_INFO("Max connections: " + std::to_string(MAX_CONNECTIONS));
    LOG_INFO("Max recv buffer: " + std::to_string(MAX_RECV_BUF_SIZE) + " bytes");
    LOG_INFO("Max send buffer: " + std::to_string(MAX_SEND_BUF_SIZE) + " bytes");

    RedisClient redis(config.redis_host, config.redis_port, config.sentinels);
    bool ready = redis.connect();
    auto retryAt = std::chrono::steady_clock::now() + std::chrono::seconds(1);


    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        LOG_ERROR("Failed to create socket");
        return 1;
    }

    int opt = 1;
    if (setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
        LOG_ERROR("Failed to set SO_REUSEADDR");
        close(listen_fd);
        return 1;
    }

    struct sockaddr_in server_addr;
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(config.port);
    server_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (const char* host = std::getenv("BIND_ADDRESS")) {
        if (inet_pton(AF_INET, host, &server_addr.sin_addr) != 1) return 1;
    }

    if (bind(listen_fd, (struct sockaddr*)&server_addr, sizeof(server_addr)) < 0) {
        LOG_ERROR("Failed to bind to port " + std::to_string(config.port));
        close(listen_fd);
        return 1;
    }

    if (listen(listen_fd, BACKLOG) < 0) {
        LOG_ERROR("Failed to listen");
        close(listen_fd);
        return 1;
    }

    set_nonblocking(listen_fd);

    int epoll_fd = epoll_create1(0);
    if (epoll_fd < 0) {
        LOG_ERROR("Failed to create epoll");
        close(listen_fd);
        return 1;
    }

    struct epoll_event ev;
    ev.events = EPOLLIN | EPOLLET;
    ev.data.fd = listen_fd;
    if (epoll_ctl(epoll_fd, EPOLL_CTL_ADD, listen_fd, &ev) < 0) {
        LOG_ERROR("Failed to add listen_fd to epoll");
        close(listen_fd);
        close(epoll_fd);
        return 1;
    }

    std::unordered_map<int, std::shared_ptr<Connection>> connections;
    int64_t event_count = 0;
    using Clock = std::chrono::steady_clock;
    dais::RouteClient router(epoll_fd);
    ChatRoom chat_room(redis,router);
    auto next_sync = Clock::now();
    auto next_check = next_sync;
    auto subscribe_at = next_sync;
    auto sample_at = next_sync;
    const char* pair=std::getenv("DAIS_OBSERVE_PAIR");
    const bool paired=pair && std::string(pair)=="1" && (chat_room.node()=="A" || chat_room.node()=="B");
    std::string topology=R"({"type":"topology","nodes":{}})";
    int notice_fd = -1;
    auto queue = [&connections, epoll_fd](int fd, const std::string& message) {
        auto it = connections.find(fd);
        if (it == connections.end() || it->second->close_expected) return;
        auto& buf = it->second->send_buf;
        if (buf.size() + message.size() + 10 > MAX_SEND_BUF_SIZE) {
            shutdown(fd, SHUT_RDWR);
            return;
        }
        auto frame = encode_frame(message);
        buf.insert(buf.end(), frame.begin(), frame.end());
        epoll_event ev{};
        ev.events = EPOLLIN | EPOLLOUT | EPOLLET;
        ev.data.fd = fd;
        epoll_ctl(epoll_fd, EPOLL_CTL_MOD, fd, &ev);
    };

    const dais::RouteClient::Complete complete=[&](int client,const std::string& lease,
                                                const dais::rpc::RouteReply& reply) {
        chat_room.route_done(client,lease,reply,queue);
    };
    struct epoll_event events[MAX_EVENTS];
    while (true) {
      try {
        if (!ready && Clock::now() >= retryAt) {
            ready = redis.connect();
            retryAt = Clock::now() + std::chrono::seconds(2);
            if (ready) LOG_INFO("Redis reconnected");
        }
        if (ready && Clock::now() >= next_check) {
            redis.verify_primary();
            next_check=Clock::now()+std::chrono::seconds(3);
        }
        if (ready && notice_fd<0 && Clock::now()>=subscribe_at) {
            notice_fd=redis.subscribe(chat_room.node());
            if (notice_fd>=0) {
                epoll_event notice{};
                notice.events=EPOLLIN;
                notice.data.fd=notice_fd;
                if (epoll_ctl(epoll_fd,EPOLL_CTL_ADD,notice_fd,&notice)<0) {
                    redis.unsubscribe();
                    notice_fd=-1;
                }
            }
            subscribe_at=Clock::now()+std::chrono::seconds(3);
            if (notice_fd>=0) {
                LOG_INFO("Redis notifications connected");
                next_sync=Clock::now();
            } else LOG_ERROR("Redis notifications unavailable, polling streams");
        }
        bool public_hint=false, mail_hint=false;
        // Bound the wait by the remaining time, even after other I/O.
        auto remaining=std::chrono::ceil<std::chrono::milliseconds>(next_sync-Clock::now());
        int nfds = epoll_wait(epoll_fd, events, MAX_EVENTS,
                              remaining.count()>0 ? static_cast<int>(remaining.count()) : 0);
        if (nfds < 0) {
            LOG_ERROR("epoll_wait failed");
            break;
        }

        for (int i = 0; i < nfds; ++i) {
            int fd = events[i].data.fd;
            ++event_count;

            if (router.owns(fd)) {
                router.receive(fd,complete);
                continue;
            }
            if (fd == notice_fd) {
                if ((events[i].events & (EPOLLERR|EPOLLHUP)) ||
                    !redis.notifications(public_hint,mail_hint)) {
                    // Closing the dedicated descriptor also removes it from epoll.
                    redis.unsubscribe();
                    notice_fd=-1;
                    subscribe_at=Clock::now()+std::chrono::seconds(3);
                    next_sync=Clock::now();
                    LOG_ERROR("Redis notifications lost, polling streams");
                }
                continue;
            }
            if (fd == listen_fd) {
                if (connections.size() >= MAX_CONNECTIONS) {
                    LOG_ERROR("Max connections reached, rejecting new connection");
                    struct sockaddr_in client_addr;
                    socklen_t client_len = sizeof(client_addr);
                    int dummy_fd = accept(listen_fd, (struct sockaddr*)&client_addr, &client_len);
                    if (dummy_fd >= 0) {
                        close(dummy_fd);
                    }
                    continue;
                }

                struct sockaddr_in client_addr;
                socklen_t client_len = sizeof(client_addr);

                while (true) {
                    int client_fd = accept(listen_fd, (struct sockaddr*)&client_addr, &client_len);
                    if (client_fd < 0) {
                        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                        LOG_ERROR("accept failed");
                        break;
                    }

                    if (connections.size() >= MAX_CONNECTIONS) {
                        LOG_ERROR("Max connections reached, closing new connection");
                        close(client_fd);
                        break;
                    }

                    set_nonblocking(client_fd);
                    auto conn = std::make_shared<Connection>(client_fd);
                    connections[client_fd] = conn;

                    struct epoll_event ev;
                    ev.events = EPOLLIN | EPOLLET;
                    ev.data.fd = client_fd;
                    if (epoll_ctl(epoll_fd, EPOLL_CTL_ADD, client_fd, &ev) < 0) {
                        LOG_ERROR("Failed to add client_fd to epoll");
                        close(client_fd);
                        connections.erase(client_fd);
                        continue;
                    }

                    char ip[INET_ADDRSTRLEN];
                    inet_ntop(AF_INET, &client_addr.sin_addr, ip, sizeof(ip));
                    LOG_INFO("New connection from " + std::string(ip) + ":" +
                            std::to_string(ntohs(client_addr.sin_port)) +
                            " (fd: " + std::to_string(client_fd) +
                            "), total connections: " + std::to_string(connections.size()));
                }
            } else if (events[i].events & (EPOLLERR | EPOLLHUP)) {
                LOG_INFO("EPOLLERR or EPOLLHUP for fd " + std::to_string(fd));
                close_connection(fd, connections, chat_room, epoll_fd);
            } else if (events[i].events & EPOLLIN) {
                auto it = connections.find(fd);
                if (it == connections.end()) continue;

                auto& conn = it->second;
                char buf[8192];

                while (true) {
                    ssize_t n = recv(fd, buf, sizeof(buf), 0);
                    if (n < 0) {
                        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                        LOG_ERROR("recv failed for fd " + std::to_string(fd));
                        close_connection(fd, connections, chat_room, epoll_fd);
                        break;
                    } else if (n == 0) {
                        LOG_INFO("Client closed connection (fd: " + std::to_string(fd) + ")");
                        close_connection(fd, connections, chat_room, epoll_fd);
                        break;
                    } else {
                        if (conn->recv_buf.size() + n > MAX_RECV_BUF_SIZE) {
                            LOG_ERROR("Recv buffer overflow for fd " + std::to_string(fd) +
                                     ", closing connection");
                            close_connection(fd, connections, chat_room, epoll_fd);
                            break;
                        }
                        conn->recv_buf.insert(conn->recv_buf.end(), buf, buf + n);

                        if (conn->state == ConnectionState::HANDSHAKE) {
                            std::string request(conn->recv_buf.begin(), conn->recv_buf.end());
                            size_t pos = request.find("\r\n\r\n");
                            if (pos != std::string::npos) {
                                std::string headers=request.substr(0,pos+2);
                                for (char& c : headers) if (c>='A' && c<='Z') c+='a'-'A';
                                bool is_websocket=headers.find("\r\nupgrade: websocket\r\n")!=std::string::npos;

                                if (!is_websocket) {
                                    std::string html_content = get_html_content();
                                    std::string response = get_http_response(html_content);
                                    conn->send_buf.insert(conn->send_buf.end(), response.begin(), response.end());
                                    conn->close_expected = true;
                                    conn->recv_buf.clear();
                                    LOG_INFO("HTTP request, sending HTML (fd: " + std::to_string(fd) + ")");

                                    struct epoll_event ev;
                                    ev.events = EPOLLIN | EPOLLOUT | EPOLLET;
                                    ev.data.fd = fd;
                                    epoll_ctl(epoll_fd, EPOLL_CTL_MOD, fd, &ev);
                                } else if (websocket_handshake(request, conn->handshake_response)) {
                                    conn->state = ConnectionState::ESTABLISHED;
                                    conn->send_buf.insert(conn->send_buf.end(),
                                                          conn->handshake_response.begin(),
                                                          conn->handshake_response.end());
                                    conn->recv_buf.clear();
                                    conn->handshake_response.clear();
                                    conn->handshake_response.shrink_to_fit();
                                    LOG_INFO("WebSocket handshake completed (fd: " + std::to_string(fd) + ")");

                                    struct epoll_event ev;
                                    ev.events = EPOLLIN | EPOLLOUT | EPOLLET;
                                    ev.data.fd = fd;
                                    epoll_ctl(epoll_fd, EPOLL_CTL_MOD, fd, &ev);
                                } else {
                                    LOG_ERROR("WebSocket handshake failed (fd: " + std::to_string(fd) + ")");
                                    close_connection(fd, connections, chat_room, epoll_fd);
                                }
                            }
                        } else {
                            while (true) {
                                std::string message;
                                size_t frame_size = 0;
                                if (decode_frame(conn->recv_buf, message, frame_size)) {
                                    try {
                                        json root = json::parse(message);
                                        std::string type = root["type"];
                                        if (!ready) {
                                            queue(fd, R"({"type":"unavailable"})");
                                        } else if (type == "join") {
                                            chat_room.handle_join(root.at("nickname"), fd, queue,
                                                root.value("resume", std::string{}),
                                                root.value("session", std::string{}),
                                                root.value("reconnect", false),root.value("afterMail",0LL));
                                        } else if (type == "chat" || type == "route") {
                                            const auto now = time(nullptr);
                                            if (conn->window != now) {
                                                conn->window = now;
                                                conn->sent = 0;
                                            }
                                            if (++conn->sent > 20)
                                                queue(fd, R"({"type":"busy"})");
                                            else if (type == "route")
                                                chat_room.route(fd,message,queue);
                                            else
                                                chat_room.handle_chat(fd, root.at("content"),
                                                    root.value("id", std::string{}), queue);
                                        } else if (type == "received" && root.at("seq").is_number_integer()) {
                                            chat_room.received(fd, root.at("seq").get<long long>(), queue);
                                        } else if (type == "history") {
                                            const auto now=time(nullptr);
                                            if (conn->history_at == now)
                                                queue(fd, R"({"type":"history_busy"})");
                                            else {
                                                conn->history_at=now;
                                                chat_room.history(fd,root.value("before",0LL),queue);
                                            }
                                        } else if (type == "topology") {
                                            if (conn->sample_at!=time(nullptr)) {
                                                conn->sample_at=time(nullptr);
                                                queue(fd,topology);
                                            }
                                        } else if (type == "ping") {
                                            queue(fd, R"({"type":"pong"})");
                                            conn->last_ping_time = time(nullptr);
                                        }
                                        if (frame_size > 0 && frame_size <= conn->recv_buf.size()) {
                                            conn->recv_buf.erase(conn->recv_buf.begin(), conn->recv_buf.begin() + frame_size);
                                        } else {
                                            break;
                                        }
                                    } catch (const json::exception& e) {
                                        LOG_ERROR("Invalid client message");
                                        conn->recv_buf.clear();
                                        break;
                                    }
                                } else {
                                    if (frame_size > 0 && frame_size <= conn->recv_buf.size()) {
                                        // 回复浏览器的关闭帧，写完后释放昵称并记录断线位置。
                                        if ((conn->recv_buf.front() & 0x0F) == 0x08) {
                                            conn->send_buf.insert(conn->send_buf.end(), {0x88, 0});
                                            conn->close_expected = true;
                                            epoll_event ev{};
                                            ev.events = EPOLLOUT | EPOLLET;
                                            ev.data.fd = fd;
                                            epoll_ctl(epoll_fd, EPOLL_CTL_MOD, fd, &ev);
                                            break;
                                        }
                                        conn->recv_buf.erase(conn->recv_buf.begin(), conn->recv_buf.begin() + frame_size);
                                    } else {
                                        break;
                                    }
                                }
                            }
                            if (conn->close_expected) break;
                        }
                    }
                }
            }
            if (events[i].events & EPOLLOUT) {
                auto it = connections.find(fd);
                if (it == connections.end()) continue;

                auto& conn = it->second;
                if (!conn->send_buf.empty()) {
                    ssize_t sent = send(fd, conn->send_buf.data(), conn->send_buf.size(), MSG_NOSIGNAL);
                    if (sent > 0) {
                        conn->send_buf.erase(conn->send_buf.begin(), conn->send_buf.begin() + sent);
                        if (!conn->send_buf.empty()) {
                            epoll_event pending{};
                            pending.events = EPOLLIN | EPOLLOUT | EPOLLET;
                            pending.data.fd = fd;
                            epoll_ctl(epoll_fd, EPOLL_CTL_MOD, fd, &pending);
                        } else {
                            if (conn->close_expected) {
                                close_connection(fd, connections, chat_room, epoll_fd);
                            } else {
                                struct epoll_event ev;
                                ev.events = EPOLLIN | EPOLLET;
                                ev.data.fd = fd;
                                epoll_ctl(epoll_fd, EPOLL_CTL_MOD, fd, &ev);
                            }
                        }
                    } else if (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                        LOG_ERROR("send failed for fd " + std::to_string(fd));
                        close_connection(fd, connections, chat_room, epoll_fd);
                    }
                }
            }
        }

        if (Clock::now() >= next_sync) {
            router.expire(complete);
            if (ready) chat_room.sync(queue);
            if (ready && Clock::now()>=sample_at) {
                sample_at=Clock::now()+std::chrono::seconds(2);
                auto row=router.snapshot();
                row.push_back(chat_room.size());
                row.push_back(notice_fd>=0);
                json nodes={{chat_room.node(),row}};
                if (paired) {
                    const auto metrics=redis.observe(chat_room.node(),json(row).dump());
                    bool a=chat_room.node()=="A";
                    auto peer=json::parse(a?metrics.second:metrics.first,nullptr,false);
                    if (peer.is_array() && peer.size()==row.size() &&
                        std::all_of(peer.begin(),peer.end(),[](const json& x){return x.is_number_unsigned();}))
                        nodes[a?"B":"A"]=peer;
                    else nodes[a?"B":"A"]=nullptr;
                }
                topology=json{{"type","topology"},{"via",chat_room.node()},{"nodes",nodes}}.dump();
            }
            next_sync = Clock::now() + std::chrono::milliseconds(60);
        } else if (ready && (public_hint || mail_hint)) {
            chat_room.on_notice(public_hint,mail_hint,queue);
        }
        time_t now = time(nullptr);
        for (auto it = connections.begin(); it != connections.end();) {
            int fd = it->first;
            auto& conn = it->second;
            if (now - conn->last_ping_time > PING_TIMEOUT) {
                LOG_INFO("Ping timeout for fd " + std::to_string(fd));
                close_connection(fd, connections, chat_room, epoll_fd);
                it = connections.begin();
            } else {
                ++it;
            }
        }

        if (nfds > 0 && event_count % 1000 == 0) {
            size_t rss = get_process_rss();
            LOG_INFO("Memory usage: " + std::to_string(rss) + " KB, connections: " +
                    std::to_string(connections.size()) + ", events processed: " + std::to_string(event_count));
        }
      } catch (const StoreFailure& e) {
        // A command may have committed before its reply was lost. Drop these
        // sockets and let clients replay their IDs after Redis recovers.
        LOG_ERROR(e.what());
        for (const auto& entry : connections) close(entry.first);
        connections.clear();
        router.reset();
        topology=R"({"type":"topology","nodes":{}})";
        sample_at=Clock::now();
        chat_room.reset();
        redis.disconnect();
        notice_fd=-1;
        subscribe_at=Clock::now();
        ready = false;
        retryAt = Clock::now() + std::chrono::seconds(1);
      }
    }

    close(listen_fd);
    close(epoll_fd);
    return 0;
}
