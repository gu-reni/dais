# dais — 分布式即时通讯系统（WebSocket 聊天室）

基于 **C++ epoll** 实现的高性能 WebSocket 聊天室，支持实时消息广播、在线用户管理、离线消息存储与心跳保活。网关采用非阻塞 I/O + 边缘触发（ET）模型，可支撑上千并发连接。

## 功能特性

- ✅ **实时消息**：用户加入聊天室后，消息实时广播给所有在线用户
- ✅ **在线用户管理**：在线列表、加入/离开通知、昵称唯一性校验
- ✅ **离线消息**：用户离线时消息存入 Redis，重连后自动拉取（保留 7 天）
- ✅ **心跳保活**：客户端每 30 秒发送 ping，服务端 65 秒超时断开
- ✅ **内存优化**：接收缓冲区 64KB、发送缓冲区 128KB 上限，最大 2000 连接

## 技术栈

| 模块 | 技术 |
|------|------|
| 网关 | C++17、epoll（ET 模式）、非阻塞 I/O |
| 通信协议 | WebSocket（RFC 6455 手写实现） |
| 消息存储 | Redis（hiredis 客户端） |
| 前端 | 原生 HTML / CSS / JavaScript |
| 构建 | CMake |
| 部署 | systemd + nginx 反向代理 |

## 架构

```
浏览器 (WebSocket 客户端)
        │
        ▼
┌─────────────────┐     ┌─────────┐
│   gateway (C++) │────▶│  Redis  │  在线状态 / 离线消息
│  epoll 事件循环  │     └─────────┘
└─────────────────┘
```

- **单进程事件循环**：一个 epoll 实例同时管理监听 socket 与所有连接，边沿触发模式下高效处理读写事件
- **Redis 职责**：维护在线用户集合（`online_set`）、昵称到 fd 的映射，以及每个用户的离线消息队列
- **前端零依赖**：纯原生 JS 通过 `window.location.host` 动态建立 WebSocket 连接，无需构建步骤

## 目录结构

```
dais/
├── gateway/                    # C++ 网关服务
│   ├── include/                # 头文件
│   │   ├── Connection.h        #   连接结构体
│   │   ├── WebSocket.h         #   WebSocket 编解码声明
│   │   ├── RedisClient.h       #   Redis 客户端
│   │   ├── ChatRoom.h          #   聊天室业务逻辑
│   │   └── nlohmann/json.hpp   #   第三方 JSON 库（单头文件）
│   ├── src/                    # 源文件
│   │   ├── main.cpp            #   主程序 + epoll 事件循环
│   │   ├── WebSocket.cpp       #   WebSocket 握手/帧编解码
│   │   ├── RedisClient.cpp     #   Redis 操作封装
│   │   └── ChatRoom.cpp        #   聊天室消息路由
│   ├── CMakeLists.txt
│   └── config.json             # 配置文件
├── web/
│   └── index.html              # 前端页面
├── scripts/
│   ├── build.sh                # 编译脚本
│   ├── run.sh                  # 启动脚本
│   └── start_gateway.sh        # 守护进程方式启动
├── experiments/
│   └── tcp_server.cpp          # 早期实验：多线程 epoll 静态文件服务器
├── chatroom.service            # systemd 服务单元（部署用）
├── nginx.conf                  # nginx 反向代理配置（部署用）
├── test_websocket.sh           # WebSocket 功能测试脚本
└── README.md
```

## 快速开始

### 依赖

- Linux 环境（使用 epoll）
- CMake ≥ 3.10、g++（支持 C++17）
- Redis：`libhiredis-dev`
- OpenSSL：`libssl-dev`

```bash
# Ubuntu/Debian 安装依赖
sudo apt install build-essential cmake libhiredis-dev libssl-dev redis-server
```

### 1. 编译

```bash
./scripts/build.sh
```

### 2. 启动

确保 Redis 已运行，然后启动网关：

```bash
./scripts/run.sh
```

### 3. 访问

浏览器打开 `http://localhost:8088/`，输入昵称即可进入聊天室。

## 配置

编辑 `gateway/config.json`：

```json
{
    "port": 8088,
    "redis_host": "localhost",
    "redis_port": 6379
}
```

| 字段 | 说明 | 默认值 |
|------|------|--------|
| `port` | 网关监听端口 | 8088 |
| `redis_host` | Redis 地址 | localhost |
| `redis_port` | Redis 端口 | 6379 |

## WebSocket 协议

客户端与网关之间通过 JSON 文本帧通信：

| 类型 | 方向 | 说明 | 示例 |
|------|------|------|------|
| `join` | 客户端 → 服务端 | 加入聊天室 | `{"type":"join","nickname":"小明"}` |
| `chat` | 客户端 → 服务端 | 发送消息 | `{"type":"chat","content":"大家好"}` |
| `ping` | 客户端 → 服务端 | 心跳保活 | `{"type":"ping"}` |
| `welcome` | 服务端 → 客户端 | 加入成功，返回在线列表 | `{"type":"welcome","online_users":[...]}` |
| `message` | 服务端 → 客户端 | 广播聊天消息 | `{"type":"message","nickname":"小明","content":"...","time":"..."}` |
| `user_join` | 服务端 → 客户端 | 用户加入通知 | `{"type":"user_join","nickname":"..."}` |
| `user_leave` | 服务端 → 客户端 | 用户离开通知 | `{"type":"user_leave","nickname":"..."}` |
| `offline_messages` | 服务端 → 客户端 | 离线消息 | `{"type":"offline_messages","messages":[...]}` |
| `error` | 服务端 → 客户端 | 错误信息 | `{"type":"error","msg":"..."}` |

## 功能测试

```bash
# 安装测试工具
sudo apt install websocat

# 加入并发送消息
(
    echo '{"type":"join","nickname":"TestUser"}'
    sleep 1
    echo '{"type":"chat","content":"Hello!"}'
) | websocat ws://127.0.0.1:8088/
```

## 部署

### systemd（常驻服务）

将 `chatroom.service` 中的路径替换为实际部署路径，然后：

```bash
sudo cp chatroom.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now chatroom
```

### nginx 反向代理

参考 `nginx.conf`，将 WebSocket 请求转发到网关端口，路径替换为实际目录。

## 故障排查

**Redis 连接失败**

```bash
redis-cli ping                # 确认 Redis 正常
sudo systemctl start redis-server
```

**端口被占用**

```bash
sudo lsof -i :8088
sudo fuser -k 8088/tcp
```

## 许可证

本项目代码仅供学习交流使用。
