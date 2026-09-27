#include "ChatRoom.h"
#include <nlohmann/json.hpp>
#include <iostream>
#include <iomanip>
#include <sstream>
#include <chrono>

using json = nlohmann::json;

/**
 * 构造函数
 * @param redis Redis 客户端实例
 */
ChatRoom::ChatRoom(RedisClient& redis) : redis_(redis) {
}

/**
 * 处理客户端加入
 * @param nickname 用户昵称
 * @param fd 文件描述符
 * @param send_callback 发送消息回调函数
 * @return 是否加入成功
 */
bool ChatRoom::handle_join(const std::string& nickname, int fd, 
                         const std::function<void(int, const std::string&)>& send_callback) {
    // 检查昵称是否已在线
    if (redis_.is_user_online(nickname)) {
        // 发送错误消息
        json error_msg;
        error_msg["type"] = "error";
        error_msg["msg"] = "Nickname already in use";
        std::string error_str = error_msg.dump();
        send_callback(fd, error_str);
        return false;
    }

    // 添加到在线用户
    if (!redis_.add_online_user(nickname, fd)) {
        // 发送错误消息
        json error_msg;
        error_msg["type"] = "error";
        error_msg["msg"] = "Failed to join chat room";
        std::string error_str = error_msg.dump();
        send_callback(fd, error_str);
        return false;
    }

    // 绑定昵称到文件描述符
    bind_nickname(fd, nickname);

    // 构建欢迎消息
    json welcome_msg;
    welcome_msg["type"] = "welcome";
    welcome_msg["nickname"] = nickname;

    // 获取在线用户列表
    auto online_users = redis_.get_all_online_users();
    json users_array = json::array();
    for (const auto& user : online_users) {
        users_array.push_back(user);
    }
    welcome_msg["online_users"] = users_array;

    // 发送欢迎消息
    std::string welcome_str = welcome_msg.dump();
    send_callback(fd, welcome_str);

    // 拉取并发送离线消息
    auto offline_msgs = redis_.pop_offline_messages(nickname);
    if (!offline_msgs.empty()) {
        json offline_msg;
        offline_msg["type"] = "offline_messages";
        json messages_array = json::array();
        for (const auto& msg : offline_msgs) {
            json parsed_msg = json::parse(msg);
            messages_array.push_back(parsed_msg);
        }
        offline_msg["messages"] = messages_array;
        std::string offline_str = offline_msg.dump();
        send_callback(fd, offline_str);
    }

    // 广播用户加入消息
    json join_msg;
    join_msg["type"] = "user_join";
    join_msg["nickname"] = nickname;
    join_msg["online_users"] = users_array;
    std::string join_str = join_msg.dump();
    broadcast(join_str, send_callback);

    std::cout << "User joined: " << nickname << " (fd: " << fd << ")" << std::endl;
    return true;
}

/**
 * 处理聊天消息
 * @param nickname 发送者昵称
 * @param content 消息内容
 * @param send_callback 发送消息回调函数
 */
void ChatRoom::handle_chat(const std::string& nickname, const std::string& content,
                         const std::function<void(int, const std::string&)>& send_callback) {
    // 构建消息
    json msg;
    msg["type"] = "message";
    msg["nickname"] = nickname;
    msg["content"] = content;
    msg["time"] = get_timestamp();

    // 广播消息给在线用户
    std::string msg_str = msg.dump();
    broadcast(msg_str, send_callback);

    // 获取所有在线用户
    auto online_users = redis_.get_all_online_users();

    // 给所有离线用户存储消息（除了发送者自己）
    for (const auto& user : online_users) {
        if (user != nickname) {
            redis_.push_offline_message(user, msg_str);
        }
    }

    std::cout << "Chat message from " << nickname << ": " << content << std::endl;
}

/**
 * 处理 ping 消息
 * @param fd 文件描述符
 * @param send_callback 发送消息回调函数
 */
void ChatRoom::handle_ping(int fd, const std::function<void(int, const std::string&)>& send_callback) {
    // 回复 pong
    json pong_msg;
    pong_msg["type"] = "pong";
    std::string pong_str = pong_msg.dump();
    send_callback(fd, pong_str);
}

/**
 * 处理客户端断开连接
 * @param fd 文件描述符
 * @param send_callback 发送消息回调函数
 */
void ChatRoom::handle_disconnect(int fd, const std::function<void(int, const std::string&)>& send_callback) {
    // 获取用户昵称
    auto nickname_opt = get_nickname(fd);
    if (!nickname_opt.has_value()) {
        return;
    }

    std::string nickname = nickname_opt.value();

    // 从在线用户中移除
    redis_.remove_online_user(nickname);

    // 从映射中移除
    fd_to_nickname_.erase(fd);

    // 获取更新后的在线用户列表
    auto online_users = redis_.get_all_online_users();
    json users_array = json::array();
    for (const auto& user : online_users) {
        users_array.push_back(user);
    }

    // 广播用户离开消息
    json leave_msg;
    leave_msg["type"] = "user_leave";
    leave_msg["nickname"] = nickname;
    leave_msg["online_users"] = users_array;
    std::string leave_str = leave_msg.dump();
    broadcast(leave_str, send_callback);

    std::cout << "User left: " << nickname << " (fd: " << fd << ")" << std::endl;
}

/**
 * 绑定昵称到文件描述符
 * @param fd 文件描述符
 * @param nickname 用户昵称
 */
void ChatRoom::bind_nickname(int fd, const std::string& nickname) {
    fd_to_nickname_[fd] = nickname;
}

/**
 * 获取用户昵称
 * @param fd 文件描述符
 * @return 用户昵称
 */
std::optional<std::string> ChatRoom::get_nickname(int fd) {
    auto it = fd_to_nickname_.find(fd);
    if (it != fd_to_nickname_.end()) {
        return it->second;
    }
    return std::nullopt;
}

/**
 * 广播消息给所有在线用户
 * @param message 消息内容
 * @param send_callback 发送消息回调函数
 */
void ChatRoom::broadcast(const std::string& message, 
                        const std::function<void(int, const std::string&)>& send_callback) {
    for (const auto& [fd, _] : fd_to_nickname_) {
        send_callback(fd, message);
    }
}

/**
 * 生成当前时间戳字符串
 * @return 时间戳字符串
 */
std::string ChatRoom::get_timestamp() {
    auto now = std::chrono::system_clock::now();
    auto time = std::chrono::system_clock::to_time_t(now);
    std::stringstream ss;
    ss << std::put_time(std::localtime(&time), "%Y-%m-%d %H:%M:%S");
    return ss.str();
}
