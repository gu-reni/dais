#include "Connection.h"
#include "WebSocket.h"
#include "RedisClient.h"
#include "ChatRoom.h"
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
#include <sstream>
#include <iomanip>
#include <chrono>
#include <unordered_map>
#include <memory>
#include <iostream>
#include <fstream>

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

struct Config {
    int port = 8084;
    std::string redis_host = "localhost";
    int redis_port = 6379;
};

bool load_config(const std::string& config_file, Config& config) {
    std::ifstream file(config_file);
    if (!file.is_open()) {
        LOG_ERROR("Failed to open config file: " + config_file);
        return false;
    }

    std::stringstream buffer;
    buffer << file.rdbuf();
    std::string content = buffer.str();

    try {
        json root = json::parse(content);
        if (root.contains("port")) config.port = root["port"];
        if (root.contains("redis_host")) config.redis_host = root["redis_host"];
        if (root.contains("redis_port")) config.redis_port = root["redis_port"];
    } catch (const json::parse_error& e) {
        LOG_ERROR("Failed to parse config file: " + std::string(e.what()));
        return false;
    }
    return true;
}

std::string get_html_content() {
    return "<!DOCTYPE html>\n"
"<html lang=\"zh-CN\">\n"
"<head>\n"
"<meta charset=\"UTF-8\">\n"
"<meta name=\"viewport\" content=\"width=device-width, initial-scale=1.0\">\n"
"<title>聊天室</title>\n"
"<style>\n"
"*{margin:0;padding:0;box-sizing:border-box}\n"
"body{font-family:Arial,sans-serif;background-color:#f0f2f5;height:100vh;display:flex;flex-direction:column}\n"
".container{display:flex;flex:1;overflow:hidden}\n"
".sidebar{width:200px;background-color:#fff;border-right:1px solid #e0e0e0;padding:10px;overflow-y:auto}\n"
".sidebar h3{margin-bottom:10px;color:#333;font-size:16px}\n"
".user-list{list-style:none}\n"
".user-list li{padding:8px;border-radius:4px;margin-bottom:5px;font-size:14px}\n"
".user-list li.self{background-color:#e6f7ff;font-weight:bold}\n"
".chat-container{flex:1;display:flex;flex-direction:column}\n"
".chat-header{background-color:#1890ff;color:white;padding:10px;text-align:center;font-size:18px;font-weight:bold}\n"
".chat-messages{flex:1;padding:20px;overflow-y:auto;background-color:#fafafa}\n"
".message{margin-bottom:15px;max-width:80%}\n"
".message-content{padding:10px;border-radius:10px;word-wrap:break-word}\n"
".message.sent .message-content{background-color:#e6f7ff;margin-left:auto;border-top-right-radius:0}\n"
".message.received .message-content{background-color:white;border:1px solid #e0e0e0;border-top-left-radius:0}\n"
".message.system .message-content{background-color:#f5f5f5;color:#666;font-style:italic;text-align:center;max-width:100%}\n"
".message-info{font-size:12px;color:#999;margin-top:5px}\n"
".message.sent .message-info{text-align:right}\n"
".chat-input{display:flex;padding:10px;background-color:white;border-top:1px solid #e0e0e0}\n"
".chat-input input{flex:1;padding:10px;border:1px solid #e0e0e0;border-radius:20px;margin-right:10px;outline:none}\n"
".chat-input button{padding:0 20px;background-color:#1890ff;color:white;border:none;border-radius:20px;cursor:pointer;font-size:14px}\n"
".chat-input button:hover{background-color:#40a9ff}\n"
".login-form{position:fixed;top:50%;left:50%;transform:translate(-50%,-50%);background-color:white;padding:30px;border-radius:10px;box-shadow:0 2px 10px rgba(0,0,0,0.1);z-index:1000}\n"
".login-form h2{margin-bottom:20px;text-align:center;color:#333}\n"
".login-form input{width:100%;padding:10px;margin-bottom:15px;border:1px solid #e0e0e0;border-radius:5px;outline:none}\n"
".login-form button{width:100%;padding:10px;background-color:#1890ff;color:white;border:none;border-radius:5px;cursor:pointer;font-size:14px}\n"
".overlay{position:fixed;top:0;left:0;width:100%;height:100%;background-color:rgba(0,0,0,0.5);z-index:999}\n"
"@media(max-width:768px){.sidebar{width:150px}.chat-messages{padding:10px}}\n"
"</style>\n"
"</head>\n"
"<body>\n"
"<div class=\"overlay\" id=\"overlay\"></div>\n"
"<div class=\"login-form\" id=\"loginForm\">\n"
"<h2>加入聊天室</h2>\n"
"<input type=\"text\" id=\"nicknameInput\" placeholder=\"请输入您的昵称\" maxlength=\"20\">\n"
"<button onclick=\"joinChat()\">加入</button>\n"
"</div>\n"
"<div class=\"container\" id=\"chatContainer\" style=\"display:none;\">\n"
"<div class=\"sidebar\">\n"
"<h3>在线用户</h3>\n"
"<ul class=\"user-list\" id=\"userList\"></ul>\n"
"</div>\n"
"<div class=\"chat-container\">\n"
"<div class=\"chat-header\">聊天室</div>\n"
"<div class=\"chat-messages\" id=\"chatMessages\"></div>\n"
"<div class=\"chat-input\">\n"
"<input type=\"text\" id=\"messageInput\" placeholder=\"输入消息...\" maxlength=\"4096\">\n"
"<button onclick=\"sendMessage()\">发送</button>\n"
"</div>\n"
"</div>\n"
"</div>\n"
"<script>\n"
"var ws=null;\n"
"var nickname=\"\";\n"
"var pingInterval=null;\n"
"\n"
"function joinChat() {\n"
"    var input=document.getElementById(\"nicknameInput\");\n"
"    nickname=input.value.trim();\n"
"    if(!nickname){alert(\"请输入昵称\");return;}\n"
"    \n"
"    var protocol=window.location.protocol===\"https:\"?\"wss:\":\"ws:\";\n"
"    ws=new WebSocket(protocol+\"//\"+window.location.host);\n"
"    \n"
"    console.log(\"正在连接 WebSocket...\");\n"
"    \n"
"    ws.onopen=function(){\n"
"        console.log(\"WebSocket 连接成功\");\n"
"        ws.send(JSON.stringify({type:\"join\",nickname:nickname}));\n"
"    };\n"
"    \n"
"    ws.onmessage=function(event){\n"
"        console.log(\"收到消息:\",event.data);\n"
"        try {\n"
"            var message=JSON.parse(event.data);\n"
"            handleMessage(message);\n"
"        } catch(e) {\n"
"            console.error(\"解析消息失败:\",e);\n"
"        }\n"
"    };\n"
"    \n"
"    ws.onclose=function(){\n"
"        console.log(\"WebSocket 连接关闭\");\n"
"        clearInterval(pingInterval);\n"
"        showLoginForm();\n"
"        addSystemMessage(\"连接已断开，请重新连接\");\n"
"    };\n"
"    \n"
"    ws.onerror=function(error){\n"
"        console.error(\"WebSocket 错误:\",error);\n"
"        showLoginForm();\n"
"        addSystemMessage(\"连接错误，请重试\");\n"
"    };\n"
"    \n"
"    startPing();\n"
"    document.getElementById(\"overlay\").style.display=\"none\";\n"
"    document.getElementById(\"loginForm\").style.display=\"none\";\n"
"    document.getElementById(\"chatContainer\").style.display=\"flex\";\n"
"}\n"
"\n"
"function handleMessage(message) {\n"
"    console.log(\"处理消息:\",message);\n"
"    switch(message.type){\n"
"        case\"welcome\":\n"
"            updateUserList(message.online_users);\n"
"            addSystemMessage(\"欢迎加入聊天室，\"+nickname+\"！\");\n"
"            break;\n"
"        case\"message\":\n"
"            addMessage(message.nickname,message.content,message.time,message.nickname===nickname);\n"
"            break;\n"
"        case\"user_join\":\n"
"            updateUserList(message.online_users);\n"
"            addSystemMessage(message.nickname+\" 加入了聊天室\");\n"
"            break;\n"
"        case\"user_leave\":\n"
"            updateUserList(message.online_users);\n"
"            addSystemMessage(message.nickname+\" 离开了聊天室\");\n"
"            break;\n"
"        case\"offline_messages\":\n"
"            if(message.messages&&message.messages.length>0){\n"
"                addSystemMessage(\"您有 \"+message.messages.length+\" 条离线消息\");\n"
"                message.messages.forEach(function(msg){\n"
"                    addMessage(msg.from,msg.content,msg.time,false);\n"
"                });\n"
"            }\n"
"            break;\n"
"        case\"pong\":\n"
"            break;\n"
"        case\"error\":\n"
"            alert(\"错误: \"+message.msg);\n"
"            showLoginForm();\n"
"            break;\n"
"        default:\n"
"            console.log(\"未知消息类型:\",message.type);\n"
"    }\n"
"}\n"
"\n"
"function sendMessage() {\n"
"    var input=document.getElementById(\"messageInput\");\n"
"    var content=input.value.trim();\n"
"    if(!content)return;\n"
"    ws.send(JSON.stringify({type:\"chat\",content:content}));\n"
"    input.value=\"\";\n"
"}\n"
"\n"
"function addMessage(sender,content,time,isSent) {\n"
"    var messagesContainer=document.getElementById(\"chatMessages\");\n"
"    var messageDiv=document.createElement(\"div\");\n"
"    messageDiv.className=\"message \"+(isSent?\"sent\":\"received\");\n"
"    var contentDiv=document.createElement(\"div\");\n"
"    contentDiv.className=\"message-content\";\n"
"    contentDiv.textContent=content;\n"
"    var infoDiv=document.createElement(\"div\");\n"
"    infoDiv.className=\"message-info\";\n"
"    infoDiv.textContent=sender+\" · \"+time;\n"
"    messageDiv.appendChild(contentDiv);\n"
"    messageDiv.appendChild(infoDiv);\n"
"    messagesContainer.appendChild(messageDiv);\n"
"    messagesContainer.scrollTop=messagesContainer.scrollHeight;\n"
"}\n"
"\n"
"function addSystemMessage(content) {\n"
"    var messagesContainer=document.getElementById(\"chatMessages\");\n"
"    var messageDiv=document.createElement(\"div\");\n"
"    messageDiv.className=\"message system\";\n"
"    var contentDiv=document.createElement(\"div\");\n"
"    contentDiv.className=\"message-content\";\n"
"    contentDiv.textContent=content;\n"
"    messageDiv.appendChild(contentDiv);\n"
"    messagesContainer.appendChild(messageDiv);\n"
"    messagesContainer.scrollTop=messagesContainer.scrollHeight;\n"
"}\n"
"\n"
"function updateUserList(users) {\n"
"    var userList=document.getElementById(\"userList\");\n"
"    userList.innerHTML=\"\";\n"
"    users.forEach(function(user){\n"
"        var li=document.createElement(\"li\");\n"
"        li.textContent=user;\n"
"        if(user===nickname)li.className=\"self\";\n"
"        userList.appendChild(li);\n"
"    });\n"
"}\n"
"\n"
"function startPing() {\n"
"    pingInterval=setInterval(function(){\n"
"        if(ws&&ws.readyState===WebSocket.OPEN){\n"
"            ws.send(JSON.stringify({type:\"ping\"}));\n"
"        }\n"
"    },30000);\n"
"}\n"
"\n"
"function showLoginForm() {\n"
"    document.getElementById(\"overlay\").style.display=\"block\";\n"
"    document.getElementById(\"loginForm\").style.display=\"block\";\n"
"    document.getElementById(\"chatContainer\").style.display=\"none\";\n"
"}\n"
"\n"
"document.getElementById(\"messageInput\").addEventListener(\"keypress\",function(e){\n"
"    if(e.key===\"Enter\")sendMessage();\n"
"});\n"
"\n"
"document.getElementById(\"nicknameInput\").addEventListener(\"keypress\",function(e){\n"
"    if(e.key===\"Enter\")joinChat();\n"
"});\n"
"</script>\n"
"</body>\n"
"</html>\n";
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
            LOG_ERROR("Failed to load config, using default values");
        }
    }

    LOG_INFO("Starting gateway server...");
    LOG_INFO("WebSocket port: " + std::to_string(config.port));
    LOG_INFO("Redis server: " + config.redis_host + ":" + std::to_string(config.redis_port));
    LOG_INFO("Max connections: " + std::to_string(MAX_CONNECTIONS));
    LOG_INFO("Max recv buffer: " + std::to_string(MAX_RECV_BUF_SIZE) + " bytes");
    LOG_INFO("Max send buffer: " + std::to_string(MAX_SEND_BUF_SIZE) + " bytes");

    RedisClient redis(config.redis_host, config.redis_port);
    if (!redis.connect()) {
        LOG_ERROR("Failed to connect to Redis");
        return 1;
    }

    ChatRoom chat_room(redis);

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
    size_t last_memory_log_time = 0;
    int64_t event_count = 0;

    struct epoll_event events[MAX_EVENTS];
    while (true) {
        int nfds = epoll_wait(epoll_fd, events, MAX_EVENTS, 1000);
        if (nfds < 0) {
            LOG_ERROR("epoll_wait failed");
            break;
        }

        for (int i = 0; i < nfds; ++i) {
            int fd = events[i].data.fd;
            ++event_count;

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
                                bool is_websocket = (request.find("Upgrade: websocket") != std::string::npos);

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
                                        if (type == "join") {
                                            std::string nickname = root["nickname"];
                                            if (!nickname.empty()) {
                                                chat_room.handle_join(nickname, fd, [&connections, epoll_fd](int fd, const std::string& message) {
                                                    auto it = connections.find(fd);
                                                    if (it != connections.end()) {
                                                        if (it->second->send_buf.size() + message.size() > MAX_SEND_BUF_SIZE) {
                                                            LOG_ERROR("Send buffer overflow for fd " + std::to_string(fd));
                                                            return;
                                                        }
                                                        auto frame = encode_frame(message);
                                                        it->second->send_buf.insert(it->second->send_buf.end(), frame.begin(), frame.end());
                                                        struct epoll_event ev;
                                                        ev.events = EPOLLIN | EPOLLOUT | EPOLLET;
                                                        ev.data.fd = fd;
                                                        epoll_ctl(epoll_fd, EPOLL_CTL_MOD, fd, &ev);
                                                    }
                                                });
                                            }
                                        } else if (type == "chat") {
                                            auto nickname_opt = chat_room.get_nickname(fd);
                                            if (nickname_opt.has_value()) {
                                                std::string content = root["content"];
                                                if (!content.empty()) {
                                                    chat_room.handle_chat(nickname_opt.value(), content, [&connections, epoll_fd](int fd, const std::string& message) {
                                                        auto it = connections.find(fd);
                                                        if (it != connections.end()) {
                                                            if (it->second->send_buf.size() + message.size() > MAX_SEND_BUF_SIZE) {
                                                                LOG_ERROR("Send buffer overflow for fd " + std::to_string(fd));
                                                                return;
                                                            }
                                                            auto frame = encode_frame(message);
                                                            it->second->send_buf.insert(it->second->send_buf.end(), frame.begin(), frame.end());
                                                            struct epoll_event ev;
                                                            ev.events = EPOLLIN | EPOLLOUT | EPOLLET;
                                                            ev.data.fd = fd;
                                                            epoll_ctl(epoll_fd, EPOLL_CTL_MOD, fd, &ev);
                                                        }
                                                    });
                                                }
                                            }
                                        } else if (type == "ping") {
                                            chat_room.handle_ping(fd, [&connections, epoll_fd](int fd, const std::string& message) {
                                                auto it = connections.find(fd);
                                                if (it != connections.end()) {
                                                    if (it->second->send_buf.size() + message.size() > MAX_SEND_BUF_SIZE) {
                                                        LOG_ERROR("Send buffer overflow for fd " + std::to_string(fd));
                                                        return;
                                                    }
                                                    auto frame = encode_frame(message);
                                                    it->second->send_buf.insert(it->second->send_buf.end(), frame.begin(), frame.end());
                                                    struct epoll_event ev;
                                                    ev.events = EPOLLIN | EPOLLOUT | EPOLLET;
                                                    ev.data.fd = fd;
                                                    epoll_ctl(epoll_fd, EPOLL_CTL_MOD, fd, &ev);
                                                }
                                            });
                                            conn->last_ping_time = time(nullptr);
                                        }
                                        if (frame_size > 0 && frame_size <= conn->recv_buf.size()) {
                                            conn->recv_buf.erase(conn->recv_buf.begin(), conn->recv_buf.begin() + frame_size);
                                        } else {
                                            break;
                                        }
                                    } catch (const json::parse_error& e) {
                                        LOG_ERROR("Failed to parse JSON: " + std::string(e.what()));
                                        conn->recv_buf.clear();
                                        break;
                                    }
                                } else {
                                    if (frame_size > 0 && frame_size <= conn->recv_buf.size()) {
                                        conn->recv_buf.erase(conn->recv_buf.begin(), conn->recv_buf.begin() + frame_size);
                                    } else {
                                        break;
                                    }
                                }
                            }
                        }
                    }
                }
            } else if (events[i].events & EPOLLOUT) {
                auto it = connections.find(fd);
                if (it == connections.end()) continue;

                auto& conn = it->second;
                if (!conn->send_buf.empty()) {
                    ssize_t sent = send(fd, conn->send_buf.data(), conn->send_buf.size(), MSG_NOSIGNAL);
                    if (sent > 0) {
                        conn->send_buf.erase(conn->send_buf.begin(), conn->send_buf.begin() + sent);
                        if (conn->send_buf.empty()) {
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

        time_t now = time(nullptr);
        for (auto it = connections.begin(); it != connections.end();) {
            int fd = it->first;
            auto& conn = it->second;
            if (conn->state == ConnectionState::ESTABLISHED && now - conn->last_ping_time > PING_TIMEOUT) {
                LOG_INFO("Ping timeout for fd " + std::to_string(fd));
                close_connection(fd, connections, chat_room, epoll_fd);
                it = connections.begin();
            } else {
                ++it;
            }
        }

        if (event_count % 1000 == 0) {
            size_t rss = get_process_rss();
            LOG_INFO("Memory usage: " + std::to_string(rss) + " KB, connections: " +
                    std::to_string(connections.size()) + ", events processed: " + std::to_string(event_count));
        }
    }

    close(listen_fd);
    close(epoll_fd);
    return 0;
}
