#pragma once
#include "RedisClient.h"
#include "RouteRpc.h"
#include <functional>
#include <optional>
#include <unordered_map>

class ChatRoom {
public:
    using Send = std::function<void(int, const std::string&)>;
    ChatRoom(RedisClient& redis, dais::RouteClient& router);
    void route_done(int fd,const std::string& lease,const dais::rpc::RouteReply& reply,const Send& send);
    void handle_join(const std::string& nickname, int fd, const Send& send,
                     const std::string& resume, const std::string& session, bool reconnect, long long after_mail);
    void handle_chat(int fd, const std::string& content, const std::string& id, const Send& send);
    void received(int fd, long long seq, const Send& send);
    void handle_disconnect(int fd, const Send& send);
    void history(int fd, long long before, const Send& send);
    const std::string& node() const { return node_; }
    size_t size() const { return clients_.size(); }
    void sync(const Send& send);
    void on_notice(bool broadcast, bool mail, const Send& send);
    void route(int fd, const std::string& raw, const Send& send);
    void reset() { clients_.clear(); members_.clear(); directory_.clear(); }

private:
    struct Client {
        std::string name, lease, resume;
        bool receipts;
        long long queued, confirmed;
        std::string uid;
        long long mail, backlog;
    };
    void broadcast(const std::string& message, const Send& send);
    std::string get_timestamp();
    RedisClient& redis_;
    dais::RouteClient& router_;
    std::string node_;
    std::unordered_map<int, Client> clients_;
    std::unordered_set<std::string> members_;
    void sync_public(const Send& send);
    void sync_mail(const Send& send, bool notified);
    std::vector<std::string> directory_;
    long long wake_ = 0;
    bool drain_ = false;
    unsigned tick_ = 0;
};
