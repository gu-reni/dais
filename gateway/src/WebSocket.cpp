#include "WebSocket.h"
#include <openssl/sha.h>
#include <openssl/bio.h>
#include <openssl/evp.h>
#include <sstream>
#include <iostream>
#include <cstring>
#include <strings.h>

/**
 * Base64 编码函数
 * @param data 要编码的数据
 * @param len 数据长度
 * @return Base64 编码后的字符串
 */
static std::string base64_encode(const unsigned char* data, size_t len) {
    BIO* bio = BIO_new(BIO_s_mem());
    BIO* b64 = BIO_new(BIO_f_base64());
    if (!bio || !b64) {
        BIO_free(bio);
        BIO_free(b64);
        return {};
    }
    BIO_set_flags(b64, BIO_FLAGS_BASE64_NO_NL);
    bio = BIO_push(b64, bio);
    if (BIO_write(bio, data, len)!=static_cast<int>(len) || BIO_flush(bio)!=1) {
        BIO_free_all(bio);
        return {};
    }
    char* out = nullptr;
    size_t out_len = BIO_get_mem_data(bio, &out);
    std::string result(out, out_len);
    BIO_free_all(bio);
    return result;
}

/**
 * 计算 WebSocket 握手密钥
 * @param key 客户端发送的密钥
 * @return 计算后的密钥
 */
static std::string compute_websocket_key(const std::string& key) {
    const std::string uuid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    std::string combined = key + uuid;

    unsigned char hash[SHA_DIGEST_LENGTH];
    SHA1(reinterpret_cast<const unsigned char*>(combined.c_str()), combined.length(), hash);

    return base64_encode(hash, SHA_DIGEST_LENGTH);
}

/**
 * WebSocket 握手函数
 * @param request 客户端握手请求
 * @param response 服务端握手响应
 * @return 是否握手成功
 */
bool websocket_handshake(const std::string& request, std::string& response) {
    std::istringstream stream(request);
    std::string line;
    std::string key;

    // 解析请求头，获取 Sec-WebSocket-Key
    while (std::getline(stream, line)) {
        if (line == "\r" || line == "\r\n") break;

        if (strncasecmp(line.c_str(), "Sec-WebSocket-Key:", 18) == 0) {
            key = line.substr(18);
            // 去除前后空白字符
            while (key.size() && (key[0] == ' ' || key[0] == '\r')) key.erase(key.begin());
            while (key.size() && (key.back() == '\r' || key.back() == '\n')) key.pop_back();
        }
    }

    if (key.empty()) {
        return false;
    }

    // 计算响应密钥
    std::string accept_key = compute_websocket_key(key);
    if (accept_key.empty()) return false;

    // 构造响应
    response = "HTTP/1.1 101 Switching Protocols\r\n";
    response += "Upgrade: websocket\r\n";
    response += "Connection: Upgrade\r\n";
    response += "Sec-WebSocket-Accept: " + accept_key + "\r\n";
    response += "\r\n";

    return true;
}

/**
 * 编码 WebSocket 帧
 * @param message 要发送的消息
 * @return 编码后的二进制帧
 */
std::vector<uint8_t> encode_frame(const std::string& message) {
    std::vector<uint8_t> frame;
    size_t msg_len = message.length();

    // 第一个字节：FIN=1, RSV=0, OPCODE=1 (文本帧)
    frame.push_back(0x81);

    // 第二个字节：MASK=0 (服务端发送不需要掩码)
    if (msg_len < 126) {
        frame.push_back(static_cast<uint8_t>(msg_len));
    } else if (msg_len < 65536) {
        frame.push_back(126);
        frame.push_back((msg_len >> 8) & 0xFF);
        frame.push_back(msg_len & 0xFF);
    } else {
        frame.push_back(127);
        for (int i = 7; i >= 0; --i) {
            frame.push_back((msg_len >> (i * 8)) & 0xFF);
        }
    }

    // 消息内容
    for (char c : message) {
        frame.push_back(static_cast<uint8_t>(c));
    }

    return frame;
}

/**
 * 解码 WebSocket 帧
 * @param data 接收到的二进制数据
 * @param out_message 解码后的消息
 * @return 是否解码成功
 */
bool decode_frame(const std::vector<uint8_t>& data, std::string& out_message) {
    size_t frame_size;
    return decode_frame(data, out_message, frame_size);
}

/**
 * 解码 WebSocket 帧（带帧大小返回）
 * @param data 接收到的二进制数据
 * @param out_message 解码后的消息
 * @param frame_size 解码的帧大小
 * @return 是否解码成功
 */
bool decode_frame(const std::vector<uint8_t>& data, std::string& out_message, size_t& frame_size) {
    if (data.size() < 2) {
        return false;
    }

    uint8_t first_byte = data[0];
    uint8_t second_byte = data[1];

    // 浏览器文本帧和控制帧必须有掩码。网关只接受有限长度的帧。
    if (!(second_byte & 0x80) || (second_byte & 0x7f) == 127) {
        frame_size = data.size();
        return false;
    }
    bool fin = (first_byte & 0x80) != 0;
    uint8_t opcode = first_byte & 0x0F;

    // 只处理文本帧
    if (!fin || opcode != 0x01) {
        // 计算帧大小，以便从缓冲区中删除
        size_t payload_len = second_byte & 0x7F;
        size_t offset = 2;

        if (payload_len == 126) {
            if (data.size() < 4) return false;
            payload_len = (data[2] << 8) | data[3];
            offset = 4;
        } else if (payload_len == 127) {
            if (data.size() < 10) return false;
            payload_len = 0;
            for (size_t i = 0; i < 8; ++i) {
                payload_len = (payload_len << 8) | data[2 + i];
            }
            offset = 10;
        }

        // 检查是否有掩码
        if (second_byte & 0x80) {
            offset += 4;
        }

        frame_size = offset + payload_len;
        if (frame_size > data.size()) {
            return false;
        }
        return false;
    }

    // 计算载荷长度
    size_t payload_len = second_byte & 0x7F;
    size_t offset = 2;

    if (payload_len == 126) {
        if (data.size() < 4) return false;
        payload_len = (data[2] << 8) | data[3];
        offset = 4;
    } else if (payload_len == 127) {
        if (data.size() < 10) return false;
        payload_len = 0;
        for (size_t i = 0; i < 8; ++i) {
            payload_len = (payload_len << 8) | data[2 + i];
        }
        offset = 10;
    }

    // 检查是否有掩码
    if (second_byte & 0x80) {
        if (data.size() < offset + 4) return false;
        std::vector<uint8_t> masking_key(data.begin() + offset, data.begin() + offset + 4);
        offset += 4;

        if (data.size() < offset + payload_len) {
            return false;
        }

        // 解码消息
        std::string message;
        for (size_t i = 0; i < payload_len; ++i) {
            uint8_t byte = data[offset + i] ^ masking_key[i % 4];
            message += static_cast<char>(byte);
        }
        out_message = message;
        frame_size = offset + payload_len;
    } else {
        // 没有掩码，直接读取
        if (data.size() < offset + payload_len) {
            return false;
        }
        out_message.assign(data.begin() + offset, data.begin() + offset + payload_len);
        frame_size = offset + payload_len;
    }

    return true;
}
