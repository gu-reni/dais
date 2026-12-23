#pragma once

#include <vector>
#include <cstdint>
#include <string>

/**
 * WebSocket 握手函数
 * @param request 客户端握手请求
 * @param response 服务端握手响应
 * @return 是否握手成功
 */
bool websocket_handshake(const std::string& request, std::string& response);

/**
 * 编码 WebSocket 帧
 * @param message 要发送的消息
 * @return 编码后的二进制帧
 */
std::vector<uint8_t> encode_frame(const std::string& message);

/**
 * 解码 WebSocket 帧
 * @param data 接收到的二进制数据
 * @param out_message 解码后的消息
 * @return 是否解码成功
 */
bool decode_frame(const std::vector<uint8_t>& data, std::string& out_message);

/**
 * 解码 WebSocket 帧（带帧大小返回）
 * @param data 接收到的二进制数据
 * @param out_message 解码后的消息
 * @param frame_size 解码的帧大小
 * @return 是否解码成功
 */
bool decode_frame(const std::vector<uint8_t>& data, std::string& out_message, size_t& frame_size);