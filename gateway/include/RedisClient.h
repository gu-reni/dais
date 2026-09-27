#pragma once

#include <string>
#include <vector>
#include <optional>
#include <unordered_set>

/**
 * Redis 客户端类
 * 用于操作 Redis 数据库，管理在线用户和离线消息
 */
class RedisClient {
public:
    /**
     * 构造函数
     * @param host Redis 服务器地址
     * @param port Redis 服务器端口
     */
    RedisClient(const std::string& host, int port);

    /**
     * 析构函数
     */
    ~RedisClient();

    /**
     * 连接到 Redis 服务器
     * @return 是否连接成功
     */
    bool connect();

    /**
     * 断开与 Redis 服务器的连接
     */
    void disconnect();

    /**
     * 添加在线用户
     * @param nickname 用户昵称
     * @param fd 文件描述符
     * @return 是否添加成功
     */
    bool add_online_user(const std::string& nickname, int fd);

    /**
     * 移除在线用户
     * @param nickname 用户昵称
     * @return 是否移除成功
     */
    bool remove_online_user(const std::string& nickname);

    /**
     * 检查用户是否在线
     * @param nickname 用户昵称
     * @return 是否在线
     */
    bool is_user_online(const std::string& nickname);

    /**
     * 获取所有在线用户
     * @return 在线用户集合
     */
    std::unordered_set<std::string> get_all_online_users();

    /**
     * 推送离线消息
     * @param nickname 用户昵称
     * @param message_json 消息 JSON 字符串
     * @return 是否推送成功
     */
    bool push_offline_message(const std::string& nickname, const std::string& message_json);

    /**
     * 拉取离线消息
     * @param nickname 用户昵称
     * @return 离线消息列表
     */
    std::vector<std::string> pop_offline_messages(const std::string& nickname);

private:
    std::string host_;  // Redis 服务器地址
    int port_;          // Redis 服务器端口
    void* context_;     // Redis 连接上下文
};
