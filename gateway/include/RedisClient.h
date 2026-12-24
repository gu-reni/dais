#pragma once
#include <string>
#include <vector>
#include <stdexcept>
#include <utility>
#include <unordered_set>

struct StoreFailure : std::runtime_error {
    using std::runtime_error::runtime_error;
};

class RedisClient {
public:
    using Entry = std::pair<long long, std::string>;
    using Endpoint = std::pair<std::string, int>;
    RedisClient(const std::string& host, int port, std::vector<Endpoint> sentinels = {});
    void verify_primary();
    std::pair<std::string,std::string> observe(const std::string& node, const std::string& metrics);
    int subscribe(const std::string& node);
    void unsubscribe();
    bool notifications(bool& broadcast, bool& mail);
    std::vector<Entry> history(long long before);
    ~RedisClient();
    bool connect();
    void disconnect();
    const std::string& epoch() const { return epoch_; }
    std::string lease(const std::string& session);
    bool claim(const std::string& name, const std::string& lease, bool takeover);
    bool renew(const std::string& name, const std::string& lease);
    void release(const std::string& name, const std::string& lease);
    std::unordered_set<std::string> get_all_online_users();
    std::string bind_mail(const std::string& name, const std::string& lease, const std::string& node);
    std::vector<std::string> directory();
    std::string route(const std::string& name, const std::string& lease, const std::string& key,
                      const std::string& payload);
    struct Mail { int fd; long long seq; std::string body; };
    std::vector<Mail> pull(const std::string& batch);
    long long mail_end(const std::string& uid);
    long long wake(const std::string& node);
    long long sequence();
    long long publish(const std::string& name, const std::string& lease,
                      const std::string& payload, const std::string& key);
    std::vector<Entry> read_after(long long cursor, long long end);
    bool remember(const std::string& name, const std::string& lease,
                  const std::string& key, long long cursor);
    long long resume(const std::string& id, long long fallback);

private:
    Endpoint discover() const;
    std::vector<Endpoint> sentinels_;
    Endpoint active_;
    std::string host_, epoch_;
    int port_;
    void* context_;
    void* subscriber_ = nullptr;
};
