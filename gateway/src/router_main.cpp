#include "Config.h"
#include "RouteRpc.h"
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <cerrno>
#include <poll.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <unistd.h>

// This path must live in a service-owned directory, never a shared /tmp.
static int listen_local(const std::string& path) {
    sockaddr_un addr{};
    if (!dais::socket_address(path,addr)) return -1;
    // Hold the lock until process exit, including after an unclean shutdown.
    int lock=open((path+".lock").c_str(),O_RDWR|O_CREAT|O_CLOEXEC|O_NOFOLLOW,0600);
    if (lock<0 || flock(lock,LOCK_EX|LOCK_NB)<0) return -1;
    struct stat st{};
    if (lstat(path.c_str(),&st)==0) {
        if (!S_ISSOCK(st.st_mode) || st.st_uid!=geteuid() || unlink(path.c_str())!=0) return -1;
    } else if (errno!=ENOENT) return -1;
    int fd=socket(AF_UNIX,SOCK_SEQPACKET|SOCK_NONBLOCK|SOCK_CLOEXEC,0);
    if (fd<0 || bind(fd,reinterpret_cast<sockaddr*>(&addr),sizeof(addr)) ||
        chmod(path.c_str(),0660) || listen(fd,16)) return -1;
    return fd;
}

using Clock=std::chrono::steady_clock;
struct Store {
    RedisClient redis;
    bool ready=false;
    Clock::time_point check{};
    explicit Store(const Config& c):redis(c.redis_host,c.redis_port,c.sentinels){}
    void unavailable() {
        redis.disconnect();
        ready=false;
        check=Clock::now()+std::chrono::seconds(1);
    }
    void maintain() {
        if (Clock::now()<check) return;
        try {
            if (ready) redis.verify_primary();
            else ready=redis.connect();
            check=Clock::now()+std::chrono::seconds(ready?3:1);
        } catch(const StoreFailure&) { unavailable(); }
    }
};

static bool process(int fd, Store& store) {
    char packet[dais::max_packet];
    auto n=recv(fd,packet,sizeof(packet),MSG_TRUNC);
    if (n<0 && (errno==EAGAIN || errno==EINTR)) return true;
    dais::rpc::RouteRequest request;
    if (n<=0 || n>static_cast<ssize_t>(sizeof(packet)) ||
        !request.ParseFromArray(packet,static_cast<int>(n)) || !request.call_id()) return false;
    dais::rpc::RouteReply reply;
    reply.set_call_id(request.call_id());
    reply.set_message_id(request.message_id());
    // RETRY is the safe default when the command outcome is uncertain.
    if (request.op()==dais::rpc::RouteRequest::HEALTH) {
        if (store.ready) reply.set_status(dais::rpc::RouteReply::READY);
    } else if (store.ready) {
        try { reply=dais::dispatch(store.redis,request); }
        catch (const StoreFailure&) { store.unavailable(); }
        catch (const nlohmann::json::exception&) { return false; }
    }
    std::string bytes;
    return reply.SerializeToString(&bytes) &&
           send(fd,bytes.data(),bytes.size(),MSG_NOSIGNAL)==static_cast<ssize_t>(bytes.size());
}

int main(int argc,char** argv) {
    Config config;
    const auto* path=std::getenv("DAIS_ROUTER_SOCKET");
    if (!path || argc!=2 || !load_config(argv[1],config)) {
        std::cerr<<"Provide DAIS_ROUTER_SOCKET and a Redis configuration file\n";
        return 1;
    }
    umask(0077);
    int server=listen_local(path);
    if (server<0) { std::cerr<<"Router socket unavailable\n";return 1; }
    Store store(config);
    std::vector<pollfd> peers{{server,POLLIN,0}};
    while (true) {
        store.maintain();
        if (poll(peers.data(),peers.size(),200)<0) {
            if (errno==EINTR) continue;
            return 1;
        }
        for(size_t i=peers.size()-1;i>0;--i) {
            auto& p=peers[i];
            if (!p.revents) continue;
            if (!(p.revents&POLLIN) || !process(p.fd,store)) {
                close(p.fd);
                peers.erase(peers.begin()+i);
            }
        }
        if (peers.front().revents&POLLIN) {
            int peer=accept4(server,nullptr,nullptr,SOCK_NONBLOCK|SOCK_CLOEXEC);
            if (peer<0) continue;
            if (peers.size()>16) close(peer);
            else peers.push_back({peer,POLLIN,0});
        }
    }
}
