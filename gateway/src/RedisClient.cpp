#include "RedisClient.h"
#include <hiredis/hiredis.h>
#include <memory>
#include <random>
#include <stdexcept>

namespace {
using Reply = std::unique_ptr<redisReply, decltype(&freeReplyObject)>;
// 只在一个事件线程中访问连接。存储不可用时由服务管理器重启并重新连接。
template<class... Args>
Reply call(void* ctx, const char* fmt, Args... args) {
    Reply r(static_cast<redisReply*>(redisCommand(static_cast<redisContext*>(ctx),
                                                   fmt, args...)), freeReplyObject);
    if (!r || r->type == REDIS_REPLY_ERROR) throw std::runtime_error("Redis command failed");
    return r;
}
}

RedisClient::RedisClient(const std::string& host, int port)
    : host_(host), owner_(std::to_string(std::random_device{}()) + "-" +
                         std::to_string(std::random_device{}())), port_(port), context_(nullptr) {}
RedisClient::~RedisClient() { disconnect(); }
bool RedisClient::connect() {
    timeval timeout{1, 0};
    auto* ctx = redisConnectWithTimeout(host_.c_str(), port_, timeout);
    context_ = ctx;
    return ctx && !ctx->err && redisSetTimeout(ctx, timeout) == REDIS_OK;
}
void RedisClient::disconnect() {
    if (context_) redisFree(static_cast<redisContext*>(context_));
    context_ = nullptr;
}

// 原子抢占昵称。每个网关进程独有 owner，旧进程无法移除新租约。
bool RedisClient::claim(const std::string& name) {
    const char* lua = R"(
        redis.replicate_commands()
        local t = tonumber(redis.call('TIME')[1])
        redis.call('ZREMRANGEBYSCORE', KEYS[1], '-inf', t)
        if redis.call('ZCARD', KEYS[1]) >= 128 then return 0 end
        if not redis.call('SET',KEYS[2],ARGV[2],'NX','EX',30) then return 0 end
        redis.call('ZADD',KEYS[1],t+30,ARGV[1])
        return 1
    )";
    return call(context_,"EVAL %s 2 dais:users dais:owner:%s %s %s", lua,
                name.c_str(), name.c_str(), owner_.c_str())->integer == 1;
}
bool RedisClient::renew(const std::string& name) {
    const char* lua = R"(
        redis.replicate_commands()
        if redis.call('GET',KEYS[2]) ~= ARGV[2] then return 0 end
        redis.call('EXPIRE',KEYS[2],30)
        redis.call('ZADD',KEYS[1],tonumber(redis.call('TIME')[1])+30,ARGV[1])
        return 1
    )";
    return call(context_,"EVAL %s 2 dais:users dais:owner:%s %s %s",lua,
                name.c_str(),name.c_str(),owner_.c_str())->integer == 1;
}
void RedisClient::release(const std::string& name) {
    const char* lua = R"(
        redis.replicate_commands()
        if redis.call('GET',KEYS[2]) ~= ARGV[2] then return 0 end
        redis.call('DEL',KEYS[2])
        return redis.call('ZREM',KEYS[1],ARGV[1])
    )";
    call(context_,"EVAL %s 2 dais:users dais:owner:%s %s %s",lua,
         name.c_str(),name.c_str(),owner_.c_str());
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
bool RedisClient::publish(const std::string& name, const std::string& payload) {
    const char* lua = R"(
        redis.replicate_commands()
        if redis.call('GET',KEYS[3]) ~= ARGV[1] then return 0 end
        local id = redis.call('INCR',KEYS[1])
        redis.call('XADD',KEYS[2],'MAXLEN',256,id..'-0','body',ARGV[2])
        redis.call('EXPIRE',KEYS[2],604800)
        return id
    )";
    return call(context_, "EVAL %s 3 dais:seq dais:stream dais:owner:%s %s %b",
        lua, name.c_str(), owner_.c_str(), payload.data(), payload.size())->integer > 0;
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
void RedisClient::remember(const std::string& key, long long cursor) {
    call(context_, "SET dais:cursor:%s %lld EX 604800", key.c_str(), cursor);
}
long long RedisClient::resume(const std::string& key, long long fallback) {
    auto r = call(context_, "GET dais:cursor:%s", key.c_str());
    return r->str ? std::stoll(r->str) : fallback;
}
