#!/bin/bash

echo "===== WebSocket 聊天室功能测试 ====="
echo ""

# 测试 1：Join 并保持连接，发送聊天消息
echo "测试 1: Join 并发送聊天消息..."
(
    sleep 1
    echo '{"type":"chat","content":"测试消息1"}'
    sleep 1
    echo '{"type":"chat","content":"测试消息2"}'
    sleep 1
) | websocat ws://127.0.0.1:8088/ 2>&1 &
WEBSOCAT_PID=$!
sleep 5
kill $WEBSOCAT_PID 2>/dev/null

echo ""
echo "测试完成！"
echo ""

# 测试 2：单独 join
echo "测试 2: 单独 Join..."
echo '{"type":"join","nickname":"TestUser2"}' | timeout 3 websocat ws://127.0.0.1:8088/ 2>&1

echo ""
echo "===== 测试完成 ====="
