#pragma once

#include <string>
#include <vector>
#include <cstdint>
#include <ctime>

enum class ConnectionState {
    HANDSHAKE,  // WebSocket 握手状态
    ESTABLISHED // 连接已建立状态
};

// 常量定义
const size_t MAX_MESSAGE_SIZE = 4096;      // 最大消息长度
const size_t MAX_RECV_BUF_SIZE = 65536;    // 最大接收缓冲区大小 (64KB)
const size_t MAX_SEND_BUF_SIZE = 131072;   // 最大发送缓冲区大小 (128KB)
const int PING_TIMEOUT = 65;               // ping 超时时间（秒）
const int MAX_CONNECTIONS = 2000;          // 最大连接数

/**
 * 客户端连接信息结构体
 * 每个连接对应一个客户端
 * 使用 RAII 管理资源
 */
struct Connection {
    int fd;
    ConnectionState state;
    std::string nickname;
    std::string handshake_response;
    std::vector<uint8_t> recv_buf;
    std::vector<uint8_t> send_buf;
    bool close_expected;
    time_t last_ping_time;
    time_t sample_at=0;
    time_t history_at = 0;
    time_t window = 0;
    int sent = 0;

    Connection(int fd_) :
        fd(fd_),
        state(ConnectionState::HANDSHAKE),
        close_expected(false),
        last_ping_time(time(nullptr)) {
    }

    bool recv_buf_overflow() const {
        return recv_buf.size() > MAX_RECV_BUF_SIZE;
    }

    bool send_buf_overflow() const {
        return send_buf.size() > MAX_SEND_BUF_SIZE;
    }

    void clear_buffers() {
        std::vector<uint8_t>().swap(recv_buf);
        std::vector<uint8_t>().swap(send_buf);
    }
};
