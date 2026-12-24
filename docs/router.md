# Dais 独立路由服务

[双路由副本与集群监控](pool.md) 介绍当前线上架构。本页用单个路由进程解释请求和回执的处理过程，保留单副本对照实验。

[协议](../gateway/proto/route.proto) · [网关客户端](../gateway/src/RouteClient.cpp) · [路由进程](../gateway/src/router_main.cpp) · [投递逻辑](../gateway/src/RouteService.cpp) · [故障实验](../tests/rpc_outage.py)

林夏在网关 A 给网关 B 的小戴发私信。假如路由进程已经写完消息，却在回复 A 之前停机，A 能不能直接重发？答案取决于 A 是否保留原始消息 ID，以及 Redis 中的去重记录是否仍在。下面用这条消息逐步解释。

## 一条私信经过哪些进程

```mermaid
flowchart LR
    L[林夏] -->|WebSocket| A[网关 A]
    A -->|Protobuf RPC| R[dais-router]
    B[网关 B] -->|Protobuf RPC| R
    R -->|Lua 校验与投递| S[(Redis)]
    S -->|唤醒与游标读取| B
    S -->|发给发送者的回显| A
    B -->|WebSocket| D[小戴]
```

1. 在 [ChatRoom::route](../gateway/src/ChatRoom.cpp) 找出发送人的来源。昵称、连接租约、网关和 uid 由当前连接确定。浏览器只能选择操作、目标和内容。
2. 网关把单聊、建群、群消息和退群映射为四种操作。网关为每个发现的路由副本建立独立连接，使用 Linux Unix 域套接字 `SOCK_SEQPACKET` 发送 Protobuf 数据包。一个请求或响应占一个包，最多 8 KiB。协议中的 Route 方法使用项目自己的收发逻辑，没有引入 gRPC。
3. 路由进程通过 poll 接入本机网关，校验目标格式、正文长度和邀请人数。Redis Lua 脚本继续核对租约、当前 uid、节点和群成员身份，在原来的去重范围内写收件箱。公开消息仍由网关直接写入公共流。
4. 网关用 epoll 异步接收结果，每个网关合计最多 64 个待处理业务调用。网关检查请求编号和消息 ID，再确认原 WebSocket 的文件描述符仍对应同一份租约，避免把迟到的回复送给复用这个编号的新连接。
5. 收件箱回显和 RPC 回复走不同路径，先后顺序不固定。打开网页的“消息路径”，选中经独立进程处理的单聊或群聊，可以看到 [RPC → Redis](rpc-mobile.png)。标记来自写入时保存的 `via` 字段，补收时仍反映原来的处理方式。

## 为什么有两种 ID

| 字段 | 由谁生成 | 重试后 | 用途 |
| --- | --- | --- | --- |
| call_id | 当前网关 | 重新分配 | 在当前连接上定位待处理调用 |
| message_id | 浏览器 | 保持不变 | 按发送者 uid 和消息 ID 查重，跨网关仍有效 |
| seq | Redis | 已存条目保留原序号 | 收件箱内的顺序与补收位置 |

每个网关会在定时检查时发现超过 500 ms 的未完成调用，关闭对应 RPC 连接，标记该连接上尚未确认的请求需要重试。页面沿用原目标与消息 ID，等待约 1.2 秒再次尝试。页面待发队列最多保留 60 秒，去重记录保留 120 秒。路由拒绝、收件人不可用与服务超时分别处理。没有路由结果时，网关不会将私信写入公共频道，也不会自行改用进程内投递。

**故障推演**　路由进程恢复后，旧请求可能已经提交。重试命中去重记录时脚本返回首次确认。若主从切换丢失了最近的记录，或者去重窗口已经结束，仍有重复或丢失的风险。服务端接收确认也不表示收件人已读。

## 本地运行与验证

先按 [项目说明](../README.md) 编译，并启动隔离的 Redis。下面的三个命令各占一个终端，在同一个仓库根目录运行。目录须仅限本人访问。生产环境应使用专用运行目录和服务组，禁止对所有用户开放套接字。

```bash
mkdir -m 700 -p build/run
DAIS_ROUTER_SOCKET="$PWD/build/run/route.sock" ./build/dais-router build/18436.json
```

```bash
DAIS_ROUTER_SOCKET="$PWD/build/run/route.sock" BIND_ADDRESS=127.0.0.1 DAIS_NODE=A ./build/gateway build/18436.json
```

```bash
DAIS_ROUTER_SOCKET="$PWD/build/run/route.sock" BIND_ADDRESS=127.0.0.1 DAIS_NODE=B ./build/gateway build/18435.json
```

路由进程只读取配置中的 Redis 地址或 Sentinel 配置，不监听配置中的 HTTP 端口。网关与路由服务应使用相同的 Redis 配置和认证环境。移除网关环境中的 `DAIS_ROUTER_SOCKET` 并重启该网关，可切回进程内模式。

### 故障演练

以下命令分别创建独立回环测试环境。要求 Redis、Nginx、Chrome、Python Playwright 可用，18544 至 18547 空闲。不要在真实服务上注入故障。

```bash
python3 tests/rpc_outage.py ./build/gateway
DAIS_TEST_RPC=1 python3 tests/routing.py ./build/gateway
DAIS_TEST_RPC=1 python3 tests/failover.py ./build/gateway
```

| 实验 | 本轮实测 |
| --- | --- |
| 暂停路由进程，让私信超时 | 网关返回 busy，另一个用户仍可通过同一网关发送公共消息。恢复后私信仅显示一次 |
| 强制停止并重启路由进程 | 新的定向消息在恢复后送达，三位用户的 WebSocket 保持连接，旁观者未收到私信帧 |
| 网关 A 停机 | 原页面切到 B，群消息和单聊分别补收，换人使用同名昵称不能接收原会话的消息 |
| 单独断开两个网关的 Redis 订阅 | 断开及重订阅后均各收到预期的 72 次投递 |

## 拆分成本

[逐轮结果](../tests/cluster/router-latency.json) · [测量方法及脚本依赖](../tests/cluster/latency.md)

对比同一版本的两个模式，Linux 同机 6 个 WebSocket 连接，双网关与 Redis 7.0.15。每轮公共频道、单聊、四人群聊分别预热 4 条，再各发 50 条。每次发送后等待 55 ms。每个模式 3 轮，交替先后次序。表中是每轮跨网关投递延迟分位数的中位数，单位 ms。

| 场景 | 进程内 P50 | RPC P50 | 进程内 P99 | RPC P99 |
| --- | ---: | ---: | ---: | ---: |
| 公共频道 | 3.18 | 3.20 | 5.05 | 6.00 |
| 单聊 | 2.57 | 2.85 | 3.09 | 3.96 |
| 四人群聊 | 3.16 | 3.38 | 5.97 | 9.49 |

每种模式正式发送 450 条消息，收到 450 次确认和 1,800 次预期投递，含 900 次跨网关投递。单聊和群聊每轮的 P99 为当轮最大值。公共频道绕过路由服务，仍有波动，不能把全部延迟差归因于进程通信。

```bash
for flag in 0 1 1 0 0 1; do
  DAIS_TEST_RPC="$flag" bash tests/cluster/latency.sh ./build/gateway
done
DAIS_TEST_RPC=1 bash tests/cluster/latency.sh ./build/gateway loss
```

## 双主机故障实验

线上演示在一台主机上运行两个网关和两个路由副本。这里单独搭建了两台 Linux 测试主机，A、B 各运行一个网关和一个本机路由进程。B 还运行一个临时 Redis，A 通过 SSH 隧道连接它。跨主机消息经 Redis 交换，Protobuf RPC 始终在各自的主机内完成。

用四个独立浏览器会话验证了以下过程。

1. A 接入一人，B 接入三人。公共频道订阅数为 2，两个收件箱各为 1。双向私信的来源网关和消息路径均符合预期。
2. A 邀请 B 的两名用户建群。首条群消息送达后，强制停止 A 的路由进程。A 发出的下一条消息收到 `busy`，留在发送队列中。B 发出的群消息仍能到达 A。
3. 重启 A 的路由进程。A 收到原消息 ID 对应的 `routed` 回执，发送队列清空。三名成员看到相同的三条消息，B 在故障期间发出的消息排在 A 重试的消息之前。群外用户没有收到定向消息帧，四条 WebSocket 连接均未更换。

### 复跑

[浏览器与隧道控制](../tests/cluster/peers.py) · [单机进程管理](../tests/cluster/peer.sh)

- 在两台独立测试机的 `~/dais` 下检出相同版本，编译得到 `build/gateway` 和 `build/dais-router`。两台机器都需要 Bash、timeout 和 redis-cli，B 还需 redis-server。
- 控制机安装 Python 3.10+、Playwright、Chrome 和 OpenSSH。配置控制机到 A、A 到 B 的 SSH 免交互登录，事先核对主机密钥并允许本地端口转发。下面的别名分别由控制机和 A 解析。
- 确认控制机上的 18564、18565，A 上的 18564 至 18566 和 B 上的 18565、18566 均空闲。测试只绑定回环地址，临时 Redis 使用随机口令，不加载线上数据。

```bash
python tests/cluster/peers.py --host-a lab-a --host-b lab-b
```

路径不同时用 `--cmd-a` 和 `--cmd-b` 指定启动命令，保留角色参数和超时。例如 `--cmd-a 'cd /srv/dais && timeout 160 bash tests/cluster/peer.sh A build'`。脚本退出时停止测试进程并清理临时文件。

**当前边界**　实验验证了单侧路由进程故障时的收发行为。实验中每个网关只有一个本机路由进程，停机期间该网关的定向消息会等待重试。线上支持本机副本发现与自动切换，未实现跨主机 RPC。路由进程仍串行执行 Redis 命令，跨主机实验未测吞吐量，不能据此推算生产容量。
