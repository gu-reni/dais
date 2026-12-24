#include "RouteRpc.h"
#include <sys/epoll.h>
#include <unistd.h>
#include <cerrno>
#include <cstdlib>
#include <stdexcept>

namespace dais {
using namespace std::chrono_literals;
using Reply=rpc::RouteReply;

RouteClient::RouteClient(int epoll):epoll_(epoll) {
    const char* root=std::getenv("DAIS_ROUTER_ROOT");
    const char* socket=std::getenv("DAIS_ROUTER_SOCKET");
    if (root && *root) {
        if (*root!='/' || (socket && *socket))
            throw std::invalid_argument("Set one absolute router root or socket");
        // Only probe the eight service-owned slots. A stale socket is not a registration.
        for (int i=1;i<=8;++i) {
            pool_.emplace_back();
            pool_.back().path=std::string(root)+"/r"+std::to_string(i)+"/route.sock";
        }
        expected_=2;
        if (auto node=std::getenv("DAIS_NODE"); node && std::string(node)=="B") preferred_=1;
    } else if (socket && *socket) {
        pool_.emplace_back();
        pool_.back().path=socket;
        expected_=1;
    }
    for (const auto& p:pool_) {
        sockaddr_un addr{};
        if (!socket_address(p.path,addr)) throw std::invalid_argument("Invalid router socket path");
    }
}
RouteClient::~RouteClient() { reset(); }
void RouteClient::reset() {
    for (auto& p:pool_) {
        if (p.fd>=0) close(p.fd);
        p.fd=-1;
        p.probe=0;
        p.ready=false;
        p.next={};
        p.calls.clear();
    }
    active_=-1;
}
bool RouteClient::owns(int fd) const {
    for (const auto& p:pool_) if (p.fd==fd) return true;
    return false;
}
size_t RouteClient::pending() const {
    size_t n=0;
    for (const auto& p:pool_) n+=p.calls.size();
    return n;
}
void RouteClient::select_peer() {
    active_=-1;
    for (int i=0;i<static_cast<int>(pool_.size());++i) {
        int slot=(i+preferred_)%pool_.size();
        if (pool_[slot].ready) { active_=slot; return; }
    }
}
std::vector<uint64_t> RouteClient::snapshot() const {
    int count=0;
    for (const auto& p:pool_) if (p.ready) ++count;
    return {static_cast<uint64_t>(count),static_cast<uint64_t>(expected_),static_cast<uint64_t>(active_+1),
            pending(),switches_,timeouts_,accepted_};
}
bool RouteClient::open_channel(Peer& p) {
    sockaddr_un addr{};
    if (!socket_address(p.path,addr)) return false;
    int fd=socket(AF_UNIX,SOCK_SEQPACKET|SOCK_NONBLOCK|SOCK_CLOEXEC,0);
    if (fd<0) return false;
    epoll_event event{};
    event.events=EPOLLIN|EPOLLRDHUP;
    event.data.fd=fd;
    if (connect(fd,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))<0 ||
        epoll_ctl(epoll_,EPOLL_CTL_ADD,fd,&event)<0) {
        close(fd);
        return false;
    }
    p.fd=fd;
    return true;
}

static bool write_request(int fd,const rpc::RouteRequest& request) {
    std::string packet;
    return request.SerializeToString(&packet) && packet.size()<=max_packet &&
           send(fd,packet.data(),packet.size(),MSG_NOSIGNAL)==static_cast<ssize_t>(packet.size());
}
bool RouteClient::submit(int client,rpc::RouteRequest& request) {
    if (active_<0 || pending()>=64) return false;
    auto& p=pool_[active_];
    request.set_call_id(++counter_);
    if (!write_request(p.fd,request)) return false;
    // Only count actual changes in the destination of business calls.
    if (last_>=0 && last_!=active_) ++switches_;
    last_=active_;
    p.calls.emplace(counter_,Pending{client,request.lease(),request.message_id(),Clock::now()+500ms});
    return true;
}
void RouteClient::drop(Peer& p,const Complete& done) {
    // Other replicas may have unrelated in-flight calls. Never clear those.
    close(p.fd);
    p.fd=-1;
    p.ready=false;
    p.probe=0;
    p.next=Clock::now()+1s;
    select_peer();
    for (const auto& [key,c]:p.calls) {
        Reply reply;
        reply.set_call_id(key);
        reply.set_message_id(c.id);
        reply.set_status(Reply::RETRY);
        done(c.client,c.lease,reply);
    }
    p.calls.clear();
}
void RouteClient::expire(const Complete& done) {
    const auto now=Clock::now();
    for (auto& p:pool_) {
        if ((p.probe && p.deadline<=now) || (!p.calls.empty() && p.calls.begin()->second.deadline<=now)) {
            ++timeouts_;
            drop(p,done);
            continue;
        }
        if (now<p.next || p.probe) continue;
        p.next=now+1s;
        if (p.fd<0 && !open_channel(p)) continue;
        rpc::RouteRequest request;
        request.set_op(rpc::RouteRequest::HEALTH);
        request.set_call_id(++counter_);
        if (!write_request(p.fd,request)) { drop(p,done);continue; }
        p.probe=counter_;
        p.deadline=now+500ms;
    }
}
void RouteClient::receive(int fd,const Complete& done) {
    for (auto& p:pool_) {
        if (p.fd!=fd) continue;
        for (int i=0;i<65;++i) {
            char packet[max_packet];
            auto n=recv(fd,packet,sizeof(packet),MSG_TRUNC);
            if (n<0 && (errno==EINTR || errno==EAGAIN)) return;
            Reply reply;
            if (n<=0 || n>static_cast<ssize_t>(sizeof(packet)) ||
                !reply.ParseFromArray(packet,static_cast<int>(n))) return drop(p,done);
            if (p.probe && reply.call_id()==p.probe) {
                if (reply.status()!=Reply::READY || !reply.message_id().empty()) return drop(p,done);
                p.ready=true;
                p.probe=0;
                select_peer();
                continue;
            }
            auto it=p.calls.find(reply.call_id());
            if (it==p.calls.end() || it->second.id!=reply.message_id() || reply.status()==Reply::READY)
                return drop(p,done);
            if (reply.status()==Reply::ACCEPTED) ++accepted_;
            done(it->second.client,it->second.lease,reply);
            p.calls.erase(it);
            if (reply.status()==Reply::RETRY) return drop(p,done);
        }
        return;
    }
}
}
