#pragma once
#include <string>
#include <vector>
#include <optional>
#include <utility>
#include <unordered_set>

class RedisClient {
public:
    using Entry = std::pair<long long, std::string>;
    RedisClient(const std::string& host, int port);
    ~RedisClient();
    bool connect();
    void disconnect();
    bool claim(const std::string& nickname);
    bool renew(const std::string& nickname);
    void release(const std::string& nickname);
    std::unordered_set<std::string> get_all_online_users();
    long long sequence();
    bool publish(const std::string& nickname, const std::string& message);
    std::vector<Entry> read_after(long long cursor, long long end);
    void remember(const std::string& id, long long cursor);
    long long resume(const std::string& id, long long fallback);

private:
    std::string host_, owner_;
    int port_;
    void* context_;
};
