#pragma once
#include "route.pb.h"
#include "RedisClient.h"
#include <chrono>
#include <functional>
#include <map>
#include <vector>
#include <sys/socket.h>
#include <sys/un.h>

namespace dais {
constexpr size_t max_packet = 8192;
bool socket_address(const std::string& path, sockaddr_un& addr);
rpc::RouteReply dispatch(RedisClient& store, const rpc::RouteRequest& request);

// One nonblocking local connection per discovered router. Replies are delivered only
// while the original WebSocket still owns the same lease.
class RouteClient {
public:
    using Complete = std::function<void(int,const std::string&,const rpc::RouteReply&)>;
    explicit RouteClient(int epoll);
    ~RouteClient();
    RouteClient(const RouteClient&) = delete;
    RouteClient& operator=(const RouteClient&) = delete;
    bool remote() const { return !pool_.empty(); }
    bool owns(int fd) const;
    std::vector<uint64_t> snapshot() const;
    bool submit(int client, rpc::RouteRequest& request);
    void receive(int fd, const Complete& done);
    void expire(const Complete& done);
    void reset();
private:
    using Clock=std::chrono::steady_clock;
    struct Pending {
        int client;
        std::string lease, id;
        Clock::time_point deadline;
    };
    struct Peer {
        std::string path;
        int fd=-1;
        bool ready=false;
        uint64_t probe=0;
        Clock::time_point next{}, deadline{};
        std::map<uint64_t,Pending> calls;
    };
    bool open_channel(Peer& p);
    void drop(Peer& p, const Complete& done);
    size_t pending() const;
    void select_peer();
    std::vector<Peer> pool_;
    int epoll_, preferred_=0, active_=-1, last_=-1, expected_=0;
    uint64_t counter_=0, switches_=0, timeouts_=0, accepted_=0;
};
}
