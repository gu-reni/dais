# Dais · 双网关公共聊天室

[在线体验](https://project.djz.asia/im/) · [浏览器回归测试](tests/reconnect.py) · [网关代码](gateway/src/)

两个浏览器分别连到 A、B 两个 C++ 网关，如何让它们看到相同顺序的消息？如果其中一个浏览器掉线、昵称又被别人用过，回来后该补哪几条？

![两个测试用户跨网关聊天和断线补收](docs/preview.png)

## 在浏览器查看消息路径

登录页可以展开“消息如何跨网关传递？”查看示意图。进入频道后点击“消息路径”，面板随收到的消息更新。点击消息旁的序号可固定该条记录，选择“跟随最新”恢复自动更新。

发送网关来自消息中的 `node`，接收网关来自建立当前会话时的 `welcome.node`。序号由共享消息流提供。面板据此展示路径，动画只表示方向，未测量各跳耗时。跨网关和离线补收可能同时发生，两项计数有重叠。退出后会话统计清零。

[手机端实测截图](docs/mobile.png) · [登录页示意图](docs/architecture.png)

## 消息怎样跨节点到达

```mermaid
flowchart LR
    a[浏览器 1] <-->|WebSocket| ga[网关 A]
    b[浏览器 2] <-->|WebSocket| gb[网关 B]
    ga <--> r[(Redis Stream)]
    gb <--> r
```

- **连接与身份**　每个网关用 epoll 管理本地连接。Redis 通过带 30 秒租约的昵称占用记录协调两个进程。浏览器身份与昵称分开处理，同名用户的消息不会被标为自己发送。
- **顺序与分发**　[RedisClient.cpp](gateway/src/RedisClient.cpp) 使用 Lua 分配序号并写入共享消息流。网关按游标轮询读取，再通过 [ChatRoom.cpp](gateway/src/ChatRoom.cpp) 分发给本地会话。消息流最多保留 256 条。
- **重连与边界**　同一浏览器用原昵称重进时，按断线标记补收最近 16 条，标记最多保留 7 天。窗口以外的消息可能丢失。没有逐消息客户端确认，也没有持久账号或跨设备同步。演示房间公开，请勿发送隐私信息。

## 本地启动两个网关

在 Linux 仓库根目录执行。需要 CMake、C++17、OpenSSL 和 hiredis 开发包，以及独立的 Redis 7 测试实例。网页随 CMake 构建嵌入网关，改动 [web/index.html](web/index.html) 后重新构建即可。

```bash
cmake -S gateway -B build
cmake --build build -j1
for p in 18436 18435; do
  printf '{"port":%s,"redis_host":"127.0.0.1","redis_port":18437}\n' "$p" > "build/$p.json"
done
redis-server --bind 127.0.0.1 --port 18437 --save "" --appendonly no
```

另开两个终端，各运行一行。打开两个地址，用不同昵称登录后互发消息。

```bash
BIND_ADDRESS=127.0.0.1 DAIS_NODE=A ./build/gateway build/18436.json
BIND_ADDRESS=127.0.0.1 DAIS_NODE=B ./build/gateway build/18435.json
```

## 验收

用空白的独立 Redis 实例执行。测试使用 Python Playwright 与本机 Chrome，会创建临时用户和消息。它会核对网关标识、同网关与跨网关消息、离线路径、固定与跟随、昵称冲突、在线收发、断线补收顺序、同名换人、重复登录不重放、16 条上限及 390 / 1280 像素布局。

```bash
DAIS_TEST_URL=http://127.0.0.1:18436/ DAIS_TEST_URL_B=http://127.0.0.1:18435/ python3 tests/reconnect.py
```
