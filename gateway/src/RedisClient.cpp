#include "RedisClient.h"
#include <hiredis/hiredis.h>
#include <iostream>
#include <cstring>
#include <nlohmann/json.hpp>

using json = nlohmann::json;

/**
 * 构造函数
 * @param host Redis 服务器地址
 * @param port Redis 服务器端口
 */
RedisClient::RedisClient(const std::string& host, int port)
    : host_(host), port_(port), context_(nullptr) {
}

/**
 * 析构函数
 */
RedisClient::~RedisClient() {
    disconnect();
}

/**
 * 连接到 Redis 服务器
 * @return 是否连接成功
 */
bool RedisClient::connect() {
    context_ = redisConnect(host_.c_str(), port_);
    if (context_ == nullptr || ((redisContext*)context_)->err) {
        if (context_) {
            std::cerr << "Redis connection error: " << ((redisContext*)context_)->errstr << std::endl;
            redisFree((redisContext*)context_);
            context_ = nullptr;
        } else {
            std::cerr << "Redis connection error: can't allocate context" << std::endl;
        }
        return false;
    }
    std::cout << "Connected to Redis server" << std::endl;
    return true;
}

/**
 * 断开与 Redis 服务器的连接
 */
void RedisClient::disconnect() {
    if (context_) {
        redisFree((redisContext*)context_);
        context_ = nullptr;
    }
}

/**
 * 添加在线用户
 * @param nickname 用户昵称
 * @param fd 文件描述符
 * @return 是否添加成功
 */
bool RedisClient::add_online_user(const std::string& nickname, int fd) {
    redisContext* ctx = (redisContext*)context_;
    if (!ctx) return false;

    // 添加到在线集合
    redisReply* reply = (redisReply*)redisCommand(ctx, "SADD online_set %s", nickname.c_str());
    if (!reply) return false;
    freeReplyObject(reply);

    // 设置昵称到文件描述符的映射
    reply = (redisReply*)redisCommand(ctx, "SET online:%s %d", nickname.c_str(), fd);
    if (!reply) return false;
    freeReplyObject(reply);

    return true;
}

/**
 * 移除在线用户
 * @param nickname 用户昵称
 * @return 是否移除成功
 */
bool RedisClient::remove_online_user(const std::string& nickname) {
    redisContext* ctx = (redisContext*)context_;
    if (!ctx) return false;

    // 从在线集合中移除
    redisReply* reply = (redisReply*)redisCommand(ctx, "SREM online_set %s", nickname.c_str());
    if (!reply) return false;
    freeReplyObject(reply);

    // 删除昵称到文件描述符的映射
    reply = (redisReply*)redisCommand(ctx, "DEL online:%s", nickname.c_str());
    if (!reply) return false;
    freeReplyObject(reply);

    return true;
}

/**
 * 检查用户是否在线
 * @param nickname 用户昵称
 * @return 是否在线
 */
bool RedisClient::is_user_online(const std::string& nickname) {
    redisContext* ctx = (redisContext*)context_;
    if (!ctx) return false;

    redisReply* reply = (redisReply*)redisCommand(ctx, "SISMEMBER online_set %s", nickname.c_str());
    if (!reply) return false;

    bool is_online = (reply->type == REDIS_REPLY_INTEGER && reply->integer == 1);
    freeReplyObject(reply);

    return is_online;
}

/**
 * 获取所有在线用户
 * @return 在线用户集合
 */
std::unordered_set<std::string> RedisClient::get_all_online_users() {
    std::unordered_set<std::string> users;
    redisContext* ctx = (redisContext*)context_;
    if (!ctx) return users;

    redisReply* reply = (redisReply*)redisCommand(ctx, "SMEMBERS online_set");
    if (!reply) return users;

    if (reply->type == REDIS_REPLY_ARRAY) {
        for (size_t i = 0; i < reply->elements; ++i) {
            if (reply->element[i]->type == REDIS_REPLY_STRING) {
                users.insert(reply->element[i]->str);
            }
        }
    }

    freeReplyObject(reply);
    return users;
}

/**
 * 推送离线消息
 * @param nickname 用户昵称
 * @param message_json 消息 JSON 字符串
 * @return 是否推送成功
 */
bool RedisClient::push_offline_message(const std::string& nickname, const std::string& message_json) {
    redisContext* ctx = (redisContext*)context_;
    if (!ctx) return false;

    // 推送消息到队列
    redisReply* reply = (redisReply*)redisCommand(ctx, "LPUSH offline:%s %s", 
                                                nickname.c_str(), message_json.c_str());
    if (!reply) return false;
    freeReplyObject(reply);

    // 设置过期时间（7天）
    reply = (redisReply*)redisCommand(ctx, "EXPIRE offline:%s 604800", nickname.c_str());
    if (!reply) return false;
    freeReplyObject(reply);

    return true;
}

/**
 * 拉取离线消息
 * @param nickname 用户昵称
 * @return 离线消息列表
 */
std::vector<std::string> RedisClient::pop_offline_messages(const std::string& nickname) {
    std::vector<std::string> messages;
    redisContext* ctx = (redisContext*)context_;
    if (!ctx) return messages;

    // 循环弹出所有消息
    while (true) {
        redisReply* reply = (redisReply*)redisCommand(ctx, "RPOP offline:%s", nickname.c_str());
        if (!reply) break;

        if (reply->type == REDIS_REPLY_STRING) {
            messages.push_back(std::string(reply->str, reply->len));
        } else {
            freeReplyObject(reply);
            break;
        }
        freeReplyObject(reply);
    }

    // 反转消息顺序，确保时间顺序正确
    std::reverse(messages.begin(), messages.end());
    return messages;
}
