#include "ChatRoom.h"
#include <nlohmann/json.hpp>
#include <iostream>
#include <iomanip>
#include <sstream>
#include <chrono>
#include <cstdlib>
#include <algorithm>

using json = nlohmann::json;

/**
 * 构造函数
 * @param redis Redis 客户端实例
 */
ChatRoom::ChatRoom(RedisClient& redis) : redis_(redis) {
    node_ = std::getenv("DAIS_NODE") ? std::getenv("DAIS_NODE") : "A";
}

/**
 * 处理客户端加入
 * @param nickname 用户昵称
 * @param fd 文件描述符
 * @param send_callback 发送消息回调函数
 * @return 是否加入成功
 */
bool ChatRoom::handle_join(const std::string& nickname, int fd, 
                         const std::function<void(int, const std::string&)>& send_callback,
                         const std::string& resume) {
    if (get_nickname(fd) || nickname.empty() || nickname.size() > 80 ||
        nickname.find_first_of("\r\n\t\0", 0, 4) != std::string::npos) {
        send_callback(fd, R"({"type":"error","msg":"Invalid nickname"})");
        return false;
    }
    if (!redis_.claim(nickname)) {
        send_callback(fd, R"({"type":"error","msg":"Nickname already in use"})");
        return false;
    }
    const auto end = redis_.sequence();
    delivered_[fd] = end;
    // 绑定昵称到文件描述符
    bind_nickname(fd, nickname);
    if (resume.size() == 32 && resume.find_first_not_of("0123456789abcdef") == std::string::npos)
        resume_[fd] = resume + ":" + nickname;

    // 构建欢迎消息
    json welcome_msg;
    welcome_msg["type"] = "welcome";
    welcome_msg["node"] = node_;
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

    if (resume_.count(fd)) {
        auto cursor = redis_.resume(resume_.at(fd), end);
        json history = json::array();
        for (const auto& [id, raw] : redis_.read_after(std::max(cursor, end - 16), end)) {
            auto msg = json::parse(raw);
            msg["seq"] = id;
            history.push_back(msg);
        }
        if (!history.empty())
            send_callback(fd, json{{"type","offline_messages"},{"messages",history}}.dump());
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
    msg["node"] = node_;

    // 广播消息给在线用户
    std::string msg_str = msg.dump();
    if (msg_str.size() > 6000) return;
    if (!redis_.publish(nickname, msg_str)) {
        for (const auto& [fd, name] : fd_to_nickname_)
            if (name == nickname)
                send_callback(fd, R"({"type":"error","msg":"Session expired"})");
    }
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

    if (auto it = resume_.find(fd); it != resume_.end()) {
        redis_.remember(it->second, delivered_.at(fd));
        resume_.erase(it);
    }
    // 从在线用户中移除
    redis_.release(nickname);
    delivered_.erase(fd);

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

// 以每个网关最慢的本地游标读取一次，按连接过滤已投递序号。
// 这里的游标表示写入网关发送队列，不等同于浏览器收件确认。
void ChatRoom::sync(const Send& send) {
    if (delivered_.empty()) return;
    const auto end = redis_.sequence();
    auto from = end;
    for (const auto& entry : delivered_) from = std::min(from, entry.second);
    for (const auto& [id, raw] : redis_.read_after(from, end)) {
        auto msg = json::parse(raw);
        msg["seq"] = id;
        const auto encoded = msg.dump();
        for (auto& [fd, cursor] : delivered_) {
            if (cursor >= id) continue;
            if (cursor + 1 < id)
                send(fd, R"({"type":"gap"})");
            send(fd, encoded);
            cursor = id;
        }
    }
    if (tick_ % 100 == 0) {
        for (const auto& [fd, name] : fd_to_nickname_) {
            if (!redis_.renew(name))
                send(fd, R"({"type":"error","msg":"Session expired"})");
        }
    }
    if (tick_++ % 5 == 0) {
        auto users = redis_.get_all_online_users();
        if (members_ != users) {
            members_ = users;
            broadcast(json{{"type","roster"},{"online_users",members_}}.dump(), send);
        }
    }
}
