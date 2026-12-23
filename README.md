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
- **重连与边界**　同一浏览器以原昵称重新进入，按收件游标补收最近 16 条，游标最多保留 7 天。超出窗口时会提示记录不完整。无跨设备账号，演示房间公开，请勿发送隐私信息。

## 发送确认与断线恢复

| 事件 | 处理方式 |
| --- | --- |
| 点击发送 | 当前页面按顺序暂存至多 16 条，逐个发送。每条带独立的随机 ID，等待服务端确认。 |
| Redis 接收 | 同一个 Lua 脚本检查连接租约、判断 ID 是否重复并写入消息流。网关返回 `ack(id,seq)`，界面显示“已接收”。这是服务端接收确认，不代表对方已读或数据已落盘。 |
| 确认丢失 | 5 秒后断开并重连，保留原 ID。相同浏览器身份、昵称和 ID 在 120 秒内命中去重记录时，服务端返回原序号。页面最多自动重试 60 秒，超时后保留待核对文本。 |
| 收到消息 | 浏览器把消息加入页面后发回 `received(seq)`。网关只接受单调递增且不超过已排队位置的确认。旧页面不支持回执，沿用退出时记录游标的方式。 |
| 网关退出或连接中断 | 客户端保留当前页面和输入草稿，指数退避并加随机抖动，支持立即重连。心跳每 10 秒发送，超过 25 秒无回复时在下次检查重连。另一个网关可用同一页面的会话凭据接管 30 秒昵称租约。过期连接无法继续写入、续租或删除新租约。 |
| Redis 不可用 | 网关关闭受影响连接并重试存储连接。浏览器在本页排队。存储重置后，已尝试过但未获确认的消息转入“未确认消息”，可人工核对后放回输入框。 |

页面队列只驻留内存，刷新、关页或退出会清除未确认消息。网关需要共享 Redis 和可转发 WebSocket 的代理才能切换。当前 Redis 是单实例，故障期间无法接收新写入。演示环境未开启持久化，重启可能清空历史、去重记录和游标。以上机制不承诺任意故障下永久保存或只投递一次。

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

## 故障测试

在 Linux 仓库根目录使用已构建的网关运行下列命令。需 Bash、Redis、Nginx、Python Playwright 和 Chrome。确保 `redis-server` 和 `nginx` 在 PATH 中，回环端口 18544 到 18547 空闲。

```bash
python3 tests/failover.py ./build/gateway
```

[测试环境脚本](tests/fault_lab.sh) 只管理自己启动的两个临时网关、Redis 和 Nginx 进程。浏览器模拟丢失发送确认和收件回执，检查断开后的重放、草稿保留、单独丢失 ACK 时的超时重试，以及 A 进程被强制终止后 B 的接管行为。最后停止并重新启动无持久化的测试 Redis，检查未确认消息与离线队列分开处理。
