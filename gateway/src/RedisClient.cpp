#include "RedisClient.h"
#include "Routing.h"
#include <hiredis/hiredis.h>
#include <memory>
#include <map>
#include <cerrno>
#include <sys/socket.h>
#include <cstdlib>
#include <arpa/inet.h>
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

RedisClient::RedisClient(const std::string& host, int port, std::vector<Endpoint> sentinels)
    : sentinels_(std::move(sentinels)), host_(host), port_(port), context_(nullptr) {}
RedisClient::~RedisClient() { disconnect(); }
namespace {
void authenticate(void* ctx) {
    const auto secret=std::getenv("DAIS_STORE_PASSWORD");
    if (secret && *secret) call(ctx,"AUTH %s",secret);
}

bool primary(void* ctx) {
    auto r = call(ctx, "ROLE");
    return r->type == REDIS_REPLY_ARRAY && r->elements && r->element[0]->str &&
           std::string(r->element[0]->str) == "master";
}
}

RedisClient::Endpoint RedisClient::discover() const {
    if (sentinels_.empty()) return {host_,port_};
    std::map<Endpoint, size_t> votes;
    for (const auto& [host,port] : sentinels_) {
        timeval timeout{0,80000};
        std::unique_ptr<redisContext,decltype(&redisFree)> ctx(
            redisConnectWithTimeout(host.c_str(),port,timeout),redisFree);
        if (!ctx || ctx->err || redisSetTimeout(ctx.get(),timeout)!=REDIS_OK) continue;
        try {
            authenticate(ctx.get());
            auto r=call(ctx.get(),"SENTINEL get-master-addr-by-name dais");
            if (r->type!=REDIS_REPLY_ARRAY || r->elements!=2 ||
                !r->element[0]->str || !r->element[1]->str) continue;
            in_addr ip{};
            char* end=nullptr;
            long masterPort=std::strtol(r->element[1]->str,&end,10);
            if (*end || masterPort<1 || masterPort>65535 ||
                inet_pton(AF_INET,r->element[0]->str,&ip)!=1) continue;
            Endpoint candidate{r->element[0]->str,static_cast<int>(masterPort)};
            if (++votes[candidate]>sentinels_.size()/2) return candidate;
        } catch (const StoreFailure&) { continue; }
    }
    throw StoreFailure("No majority for Redis primary");
}

// Short-lived telemetry is independent of message history and never contains user IDs.
std::pair<std::string,std::string> RedisClient::observe(const std::string& node,const std::string& metrics) {
    call(context_,"SET dais:health:%s %s EX 8",node.c_str(),metrics.c_str());
    auto rows=call(context_,"MGET dais:health:A dais:health:B");
    auto sample=[&](size_t i) -> std::string {
        if (rows->type!=REDIS_REPLY_ARRAY || rows->elements<=i) return {};
        auto* entry=rows->element[i];
        if (entry->type!=REDIS_REPLY_STRING || entry->len>512) return {};
        return std::string(entry->str,entry->len);
    };
    return {sample(0),sample(1)};
}

void RedisClient::verify_primary() {
    if ((!sentinels_.empty() && discover()!=active_) || !primary(context_))
        throw StoreFailure("Redis primary changed");
}

bool RedisClient::connect() {
    disconnect();
    try {
        active_ = discover();
        timeval timeout{1,0};
        auto* ctx=redisConnectWithTimeout(active_.first.c_str(),active_.second,timeout);
        context_=ctx;
        if (!ctx || ctx->err || redisSetTimeout(ctx,timeout)!=REDIS_OK)
            throw StoreFailure("Redis primary unavailable");
        authenticate(ctx);
        if (!primary(ctx)) throw StoreFailure("Redis role mismatch");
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

// This socket only carries wakeups. Never switch the command socket to
// subscription mode. Its lifetime follows the selected primary.
void RedisClient::unsubscribe() {
    if (subscriber_) redisFree(static_cast<redisContext*>(subscriber_));
    subscriber_ = nullptr;
}

int RedisClient::subscribe(const std::string& node) {
    unsubscribe();
    timeval limit{0, 150000};
    std::unique_ptr<redisContext, decltype(&redisFree)> ctx(
        redisConnectWithTimeout(active_.first.c_str(),active_.second,limit),redisFree);
    if (!ctx || ctx->err || redisSetTimeout(ctx.get(),limit)!=REDIS_OK) return -1;
    try {
        authenticate(ctx.get());
        const auto inbox="dais:notify:mail:"+node;
        auto first=call(ctx.get(),"SUBSCRIBE dais:notify:public %s",inbox.c_str());
        auto ack=[](const Reply& r, const std::string& channel) {
            return r && r->type==REDIS_REPLY_ARRAY && r->elements==3 &&
                r->element[0]->str && std::string(r->element[0]->str)=="subscribe" &&
                r->element[1]->str && r->element[1]->str==channel;
        };
        if (!ack(first,"dais:notify:public")) return -1;
        void* raw=nullptr;
        if (redisGetReply(ctx.get(),&raw)!=REDIS_OK) return -1;
        Reply second(static_cast<redisReply*>(raw),freeReplyObject);
        if (!ack(second,inbox)) return -1;
    } catch (const StoreFailure&) {
        return -1;
    }
    const int fd=ctx->fd;
    subscriber_=ctx.release();
    return fd;
}

// Level-triggered epoll: consume one bounded chunk per turn. hiredis retains
// partial frames. Collapse a burst into at most one pull for each stream kind.
bool RedisClient::notifications(bool& broadcast, bool& mail) {
    auto* ctx=static_cast<redisContext*>(subscriber_);
    if (!ctx) return false;
    char data[16384];
    const auto n=recv(ctx->fd,data,sizeof(data),MSG_DONTWAIT);
    if (n<0) return errno==EAGAIN || errno==EWOULDBLOCK || errno==EINTR;
    if (!n || redisReaderFeed(ctx->reader,data,n)!=REDIS_OK) return false;
    for (;;) {
        void* raw=nullptr;
        if (redisGetReplyFromReader(ctx,&raw)!=REDIS_OK) return false;
        if (!raw) return true;
        Reply r(static_cast<redisReply*>(raw),freeReplyObject);
        if (r->type!=REDIS_REPLY_ARRAY || r->elements!=3 ||
            !r->element[0]->str || !r->element[1]->str ||
            std::string(r->element[0]->str)!="message") return false;
        if (std::string(r->element[1]->str)=="dais:notify:public") broadcast=true;
        else mail=true;
    }
}

void RedisClient::disconnect() {
    unsubscribe();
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
        redis.call('DEL','dais:where:'..ARGV[1])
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
        local where='dais:where:'..ARGV[1]
        local value=redis.call('GET',where)
        if value then
            redis.call('EXPIRE',where,30)
            local uid=cjson.decode(value).uid
            redis.call('EXPIRE','dais:addr:'..uid,1800)
            redis.call('EXPIRE','dais:mailseq:'..uid,3600)
            redis.call('EXPIRE','dais:id:'..string.sub(ARGV[2],1,33)..ARGV[1],1800)
        end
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
        redis.call('DEL',KEYS[2],'dais:where:'..ARGV[1])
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
        redis.pcall('PUBLISH','dais:notify:public','1')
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

// Exclusive numeric upper bound. One extra entry determines whether to offer another page.
std::vector<RedisClient::Entry> RedisClient::history(long long before) {
    std::vector<Entry> rows;
    if (before <= 1) return rows;
    auto r = call(context_, "XREVRANGE dais:stream %lld-0 - COUNT 17", before-1);
    for (size_t i=0; i<r->elements; ++i) {
        auto* entry=r->element[i];
        rows.emplace_back(std::stoll(entry->element[0]->str),entry->element[1]->element[1]->str);
    }
    return rows;
}

std::string RedisClient::bind_mail(const std::string& name, const std::string& lease,
                                   const std::string& node) {
    const auto key=lease.substr(0,33)+name;
    auto r=call(context_, "EVAL %s 3 dais:owner:%s dais:id:%s dais:where:%s %s %s %s %s",
                routing::bind,name.c_str(),key.c_str(),name.c_str(),lease.c_str(),
                nonce().c_str(),name.c_str(),node.c_str());
    return r->str;
}
std::vector<std::string> RedisClient::directory() {
    auto r=call(context_,"EVAL %s 0",routing::directory);
    std::vector<std::string> rows;
    for(size_t i=0;i<r->elements;++i) rows.emplace_back(r->element[i]->str);
    return rows;
}
std::string RedisClient::route(const std::string& name, const std::string& lease,
                               const std::string& key, const std::string& payload) {
    auto r=call(context_,"EVAL %s 2 dais:owner:%s dais:routed:%s %s %s %s",
                routing::publish,name.c_str(),key.c_str(),lease.c_str(),payload.c_str(),
                nonce().c_str());
    return r->str;
}
long long RedisClient::mail_end(const std::string& uid) {
    auto r=call(context_,"GET dais:mailseq:%s",uid.c_str());
    return r->str ? std::stoll(r->str) : 0;
}
long long RedisClient::wake(const std::string& node) {
    auto r=call(context_,"GET dais:wake:%s",node.c_str());
    return r->str ? std::stoll(r->str) : 0;
}
std::vector<RedisClient::Mail> RedisClient::pull(const std::string& batch) {
    auto r=call(context_,"EVAL %s 0 %s",routing::pull,batch.c_str());
    std::vector<Mail> rows;
    for(size_t i=0;i<r->elements;++i) {
        const auto pair=r->element[i];
        const auto stream=pair->element[1];
        for(size_t j=0;j<stream->elements;++j) {
            const auto row=stream->element[j];
            rows.push_back({static_cast<int>(pair->element[0]->integer),
                            std::stoll(row->element[0]->str),row->element[1]->element[1]->str});
        }
    }
    return rows;
}
