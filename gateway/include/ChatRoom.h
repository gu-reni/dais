#pragma once
#include "RedisClient.h"
#include <functional>
#include <optional>
#include <unordered_map>

class ChatRoom {
public:
    using Send = std::function<void(int, const std::string&)>;
    explicit ChatRoom(RedisClient& redis);
    void handle_join(const std::string& nickname, int fd, const Send& send,
                     const std::string& resume, const std::string& session, bool reconnect);
    void handle_chat(int fd, const std::string& content, const std::string& id, const Send& send);
    void received(int fd, long long seq, const Send& send);
    void handle_disconnect(int fd, const Send& send);
    void history(int fd, long long before, const Send& send);
    void sync(const Send& send);
    void reset() { clients_.clear(); members_.clear(); }

private:
    struct Client {
        std::string name, lease, resume;
        bool receipts;
        long long queued, confirmed;
    };
    void broadcast(const std::string& message, const Send& send);
    std::string get_timestamp();
    RedisClient& redis_;
    std::string node_;
    std::unordered_map<int, Client> clients_;
    std::unordered_set<std::string> members_;
    unsigned tick_ = 0;
};
