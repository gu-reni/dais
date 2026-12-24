#pragma once
#include "route.pb.h"
#include "RedisClient.h"
#include <chrono>
#include <functional>
#include <map>
#include <sys/socket.h>
#include <sys/un.h>

namespace dais {
constexpr size_t max_packet = 8192;
bool socket_address(const std::string& path, sockaddr_un& addr);
rpc::RouteReply dispatch(RedisClient& store, const rpc::RouteRequest& request);

// One nonblocking local connection per gateway. Replies are delivered only
// while the original WebSocket still owns the same lease.
class RouteClient {
public:
    using Complete = std::function<void(int,const std::string&,const rpc::RouteReply&)>;
    explicit RouteClient(int epoll);
    ~RouteClient();
    RouteClient(const RouteClient&) = delete;
    RouteClient& operator=(const RouteClient&) = delete;
    bool remote() const { return !path_.empty(); }
    int fd() const { return fd_; }
    bool submit(int client, rpc::RouteRequest& request);
    void receive(const Complete& done);
    void expire(const Complete& done);
    void reset();
private:
    using Clock=std::chrono::steady_clock;
    struct Pending {
        int client;
        std::string lease, id;
        Clock::time_point deadline;
    };
    bool open_channel();
    void retry(const Complete& done);
    std::map<uint64_t,Pending> calls_;
    int epoll_, fd_=-1;
    uint64_t counter_=0;
    std::string path_;
};
}
