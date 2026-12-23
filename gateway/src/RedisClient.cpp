#include "RedisClient.h"
#include <hiredis/hiredis.h>
#include <memory>
#include <random>
#include <stdexcept>

namespace {
using Reply = std::unique_ptr<redisReply, decltype(&freeReplyObject)>;
std::string nonce() {
    std::random_device rnd;
    return std::to_string(rnd()) + "-" + std::to_string(rnd()) + "-" + std::to_string(rnd());
}
template<class... Args>
Reply call(void* ctx, const char* fmt, Args... args) {
    Reply r(static_cast<redisReply*>(redisCommand(static_cast<redisContext*>(ctx),
                                                   fmt, args...)), freeReplyObject);
    if (!r || r->type == REDIS_REPLY_ERROR) throw StoreFailure("Redis command failed");
    return r;
}
}

RedisClient::RedisClient(const std::string& host, int port)
    : host_(host), port_(port), context_(nullptr) {}
RedisClient::~RedisClient() { disconnect(); }
bool RedisClient::connect() {
    disconnect();
    timeval timeout{1, 0};
    auto* ctx = redisConnectWithTimeout(host_.c_str(), port_, timeout);
    context_ = ctx;
    if (!ctx || ctx->err || redisSetTimeout(ctx, timeout) != REDIS_OK) return false;
    try {
        call(ctx, "SET dais:epoch %s NX", nonce().c_str());
        auto r = call(ctx, "GET dais:epoch");
        if (!r->str) return false;
        epoch_ = r->str;
        return true;
    } catch (const StoreFailure&) {
        disconnect();
        return false;
    }
}
void RedisClient::disconnect() {
    if (context_) redisFree(static_cast<redisContext*>(context_));
    context_ = nullptr;
}

// Each socket gets a unique fencing token. Only a matching page session may
// immediately replace a stale connection, including on the same gateway.
std::string RedisClient::lease(const std::string& session) {
    return session + ":" + nonce();
}
bool RedisClient::claim(const std::string& name, const std::string& lease, bool takeover) {
    const char* lua = R"(
        redis.replicate_commands()
        local t = tonumber(redis.call('TIME')[1])
        redis.call('ZREMRANGEBYSCORE', KEYS[1], '-inf', t)
        local old = redis.call('GET',KEYS[2])
        if old then
            if ARGV[3] ~= '1' or string.sub(old,1,33) ~= string.sub(ARGV[2],1,33) then return 0 end
        elseif redis.call('ZCARD',KEYS[1]) >= 128 then return 0 end
        redis.call('SET',KEYS[2],ARGV[2],'EX',30)
        redis.call('ZADD',KEYS[1],t+30,ARGV[1])
        return 1
    )";
    return call(context_,"EVAL %s 2 dais:users dais:owner:%s %s %s %d", lua,
                name.c_str(), name.c_str(), lease.c_str(), takeover ? 1 : 0)->integer == 1;
}
bool RedisClient::renew(const std::string& name, const std::string& lease) {
    const char* lua = R"(
        redis.replicate_commands()
        if redis.call('GET',KEYS[2]) ~= ARGV[2] then return 0 end
        redis.call('EXPIRE',KEYS[2],30)
        redis.call('ZADD',KEYS[1],tonumber(redis.call('TIME')[1])+30,ARGV[1])
        return 1
    )";
    return call(context_,"EVAL %s 2 dais:users dais:owner:%s %s %s",lua,
                name.c_str(),name.c_str(),lease.c_str())->integer == 1;
}
void RedisClient::release(const std::string& name, const std::string& lease) {
    const char* lua = R"(
        redis.replicate_commands()
        if redis.call('GET',KEYS[2]) ~= ARGV[2] then return 0 end
        redis.call('DEL',KEYS[2])
        return redis.call('ZREM',KEYS[1],ARGV[1])
    )";
    call(context_,"EVAL %s 2 dais:users dais:owner:%s %s %s",lua,
         name.c_str(),name.c_str(),lease.c_str());
}

std::unordered_set<std::string> RedisClient::get_all_online_users() {
    const char* lua = R"(
        redis.replicate_commands()
        redis.call('ZREMRANGEBYSCORE',KEYS[1],'-inf',redis.call('TIME')[1])
        return redis.call('ZRANGE',KEYS[1],0,-1)
    )";
    auto r = call(context_, "EVAL %s 1 dais:users", lua);
    std::unordered_set<std::string> users;
    for (size_t i=0; i<r->elements; ++i) users.insert(r->element[i]->str);
    return users;
}

// 各网关独立消费同一条流。消息序号同时作为实时投递及离线恢复的位置。
long long RedisClient::sequence() {
    auto r = call(context_, "GET dais:seq");
    return r->str ? std::stoll(r->str) : 0;
}
// The deduplication record and stream append share one Redis operation.
// Key scope is the browser resume ID, nickname and immutable message ID.
long long RedisClient::publish(const std::string& name, const std::string& lease,
                               const std::string& payload, const std::string& key) {
    const char* lua = R"(
        redis.replicate_commands()
        if redis.call('GET',KEYS[3]) ~= ARGV[1] then return 0 end
        if ARGV[3] == '1' then
            local previous = redis.call('GET',KEYS[4])
            if previous then return tonumber(previous) end
        end
        local id = redis.call('INCR',KEYS[1])
        redis.call('XADD',KEYS[2],'MAXLEN',256,id..'-0','body',ARGV[2])
        redis.call('EXPIRE',KEYS[2],604800)
        if ARGV[3] == '1' then redis.call('SET',KEYS[4],id,'EX',120) end
        return id
    )";
    return call(context_, "EVAL %s 4 dais:seq dais:stream dais:owner:%s dais:sent:%s %s %b %d",
        lua, name.c_str(), key.c_str(), lease.c_str(), payload.data(), payload.size(),
        key.empty() ? 0 : 1)->integer;
}
std::vector<RedisClient::Entry> RedisClient::read_after(long long cursor, long long end) {
    std::vector<Entry> entries;
    if (end <= cursor) return entries;
    auto r = call(context_, "XRANGE dais:stream %lld-0 %lld-0", cursor+1, end);
    for (size_t i=0; i<r->elements; ++i) {
        auto* item = r->element[i];
        entries.emplace_back(std::stoll(item->element[0]->str),
                             item->element[1]->element[1]->str);
    }
    return entries;
}
bool RedisClient::remember(const std::string& name, const std::string& lease,
                           const std::string& key, long long cursor) {
    const char* lua = R"(
        if redis.call('GET',KEYS[1]) ~= ARGV[1] then return 0 end
        local old = tonumber(redis.call('GET',KEYS[2]) or '-1')
        if tonumber(ARGV[2]) >= old then redis.call('SET',KEYS[2],ARGV[2],'EX',604800) end
        return 1
    )";
    return call(context_, "EVAL %s 2 dais:owner:%s dais:cursor:%s %s %lld",
                lua, name.c_str(), key.c_str(), lease.c_str(), cursor)->integer == 1;
}
long long RedisClient::resume(const std::string& key, long long fallback) {
    auto r = call(context_, "GET dais:cursor:%s", key.c_str());
    return r->str ? std::stoll(r->str) : fallback;
}
