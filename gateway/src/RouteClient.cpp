#include "RouteRpc.h"
#include <sys/socket.h>
#include <sys/epoll.h>
#include <unistd.h>
#include <cerrno>
#include <cstdlib>

namespace dais {
RouteClient::RouteClient(int epoll):epoll_(epoll) {
    if (const auto* path=std::getenv("DAIS_ROUTER_SOCKET")) path_=path;
}
RouteClient::~RouteClient() { reset(); }
void RouteClient::reset() {
    if (fd_>=0) close(fd_);
    fd_=-1;
    calls_.clear();
}
bool RouteClient::open_channel() {
    sockaddr_un addr{};
    if (!socket_address(path_,addr)) return false;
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
    fd_=fd;
    return true;
}
bool RouteClient::submit(int client,rpc::RouteRequest& request) {
    if (calls_.size()>=64 || (fd_<0 && !open_channel())) return false;
    request.set_call_id(++counter_);
    std::string packet;
    if (!request.SerializeToString(&packet) || packet.size()>max_packet) return false;
    if (send(fd_,packet.data(),packet.size(),MSG_NOSIGNAL)!=static_cast<ssize_t>(packet.size()))
        return false;
    calls_.emplace(counter_,Pending{client,request.lease(),request.message_id(),
                                  Clock::now()+std::chrono::milliseconds(500)});
    return true;
}
void RouteClient::retry(const Complete& done) {
    for (const auto& [key,p]:calls_) {
        rpc::RouteReply reply;
        reply.set_call_id(key);
        reply.set_message_id(p.id);
        reply.set_status(rpc::RouteReply::RETRY);
        done(p.client,p.lease,reply);
    }
    reset();
}
void RouteClient::expire(const Complete& done) {
    if (!calls_.empty() && calls_.begin()->second.deadline<=Clock::now()) retry(done);
}
void RouteClient::receive(const Complete& done) {
    // A half-closed socket may still have accepted responses in the queue.
    for (int i=0;i<64;++i) {
        char packet[max_packet];
        auto n=recv(fd_,packet,sizeof(packet),MSG_TRUNC);
        if (n<0 && (errno==EINTR || errno==EAGAIN)) return;
        rpc::RouteReply reply;
        if (n<=0 || n>static_cast<ssize_t>(sizeof(packet)) ||
            !reply.ParseFromArray(packet,static_cast<int>(n))) return retry(done);
        auto it=calls_.find(reply.call_id());
        if (it==calls_.end() || it->second.id!=reply.message_id()) return retry(done);
        done(it->second.client,it->second.lease,reply);
        calls_.erase(it);
    }
}
}
