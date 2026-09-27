#!/bin/bash

# 进入网关目录
cd "$(dirname "$0")/../gateway"

# 检查构建文件是否存在
if [ ! -f "build/gateway" ]; then
    echo "错误: Gateway 可执行文件不存在，请先运行 build.sh"
    exit 1
fi

# 清理旧进程
pkill -f "gateway config.json" 2>/dev/null
sleep 1

# 启动网关（使用 () 确保在子 shell 中运行，不会立即退出）
echo "启动网关服务..."
(
    ./build/gateway config.json &
    sleep 2

    # 检查是否启动成功
    if netstat -tuln | grep -q 8088; then
        echo "✓ 网关服务启动成功！"
        echo "  - 端口: 8088"
        echo "  - 监听地址: 0.0.0.0:8088"
        echo ""
        echo "访问地址:"
        echo "  - WebSocket: ws://localhost:8088/"
        echo "  - HTTP: http://localhost:8088/"
        echo ""
        echo "查看日志: tail -f /tmp/gateway.log"
        echo "停止服务: pkill -f 'gateway config.json'"
    else
        echo "错误: 网关服务启动失败"
        exit 1
    fi
)
