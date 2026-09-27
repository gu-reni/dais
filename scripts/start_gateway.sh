#!/bin/bash

set -e

# 进入网关目录
cd "$(dirname "$0")/../gateway"

# 检查构建文件是否存在
if [ ! -f "build/gateway" ]; then
    echo "Gateway executable not found. Please run build.sh first."
    exit 1
fi

# 清理旧进程
pkill -f "gateway config.json" 2>/dev/null

# 启动网关（守护进程模式）
echo "Starting gateway on port 8088..."
nohup ./build/gateway config.json > /dev/null 2>&1 &

# 等待服务启动
sleep 3

# 检查服务状态
if netstat -tuln | grep -q 8088; then
    echo "Gateway started successfully on port 8088"
    echo "Access URL: http://localhost:8088/"
else
    echo "Failed to start gateway. Check logs."
    exit 1
fi
