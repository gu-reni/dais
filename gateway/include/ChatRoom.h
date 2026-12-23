#pragma once

#include "RedisClient.h"
#include <functional>
#include <string>
#include <unordered_map>

/**
 * 聊天室类
 * 处理聊天室业务逻辑，包括消息广播、用户加入/离开等
 */
class ChatRoom {
public:
    /**
     * 构造函数
     * @param redis Redis 客户端实例
     */
    ChatRoom(RedisClient& redis);

    /**
     * 处理客户端加入
     * @param nickname 用户昵称
     * @param fd 文件描述符
     * @param send_callback 发送消息回调函数
     * @return 是否加入成功
     */
    bool handle_join(const std::string& nickname, int fd, 
                    const std::function<void(int, const std::string&)>& send_callback,
                    const std::string& resume = {});

    /**
     * 处理聊天消息
     * @param nickname 发送者昵称
     * @param content 消息内容
     * @param send_callback 发送消息回调函数
     */
    void handle_chat(const std::string& nickname, const std::string& content,
                    const std::function<void(int, const std::string&)>& send_callback);

    /**
     * 处理 ping 消息
     * @param fd 文件描述符
     * @param send_callback 发送消息回调函数
     */
    void handle_ping(int fd, const std::function<void(int, const std::string&)>& send_callback);

    /**
     * 处理客户端断开连接
     * @param fd 文件描述符
     * @param send_callback 发送消息回调函数
     */
    void handle_disconnect(int fd, const std::function<void(int, const std::string&)>& send_callback);

    /**
     * 绑定昵称到文件描述符
     * @param nickname 用户昵称
     * @param fd 文件描述符
     */
    void bind_nickname(int fd, const std::string& nickname);

    /**
     * 获取用户昵称
     * @param fd 文件描述符
     * @return 用户昵称
     */
    std::optional<std::string> get_nickname(int fd);

    using Send = std::function<void(int, const std::string&)>;
    void sync(const Send& send);
private:
    std::string node_;
    std::unordered_map<int, long long> delivered_;
    std::unordered_set<std::string> members_;
    long long tick_ = 0;
    std::unordered_map<int, std::string> resume_;
    /**
     * 广播消息给所有在线用户
     * @param message 消息内容
     * @param send_callback 发送消息回调函数
     */
    void broadcast(const std::string& message, 
                  const std::function<void(int, const std::string&)>& send_callback);

    /**
     * 生成当前时间戳字符串
     * @return 时间戳字符串
     */
    std::string get_timestamp();

    RedisClient& redis_;  // Redis 客户端引用
    std::unordered_map<int, std::string> fd_to_nickname_;  // 文件描述符到昵称的映射
};
