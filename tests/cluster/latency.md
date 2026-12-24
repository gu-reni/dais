# 消息通知与补收实验

[逐轮数据](latency.json) · [客户端](latency.cjs) · [隔离环境](latency.sh) · [路由学习笔记](../../docs/routing.md)

## 为什么会等两次

在旧版 [7720b72](https://github.com/gu-reni/dais/tree/7720b7244433e8a6cab815feacc08041a96e6f61) 中，网关完成一次同步后会设定下次检查时间。假设目标是 60 ms 后，期间另一个连接在第 55 ms 唤醒了 epoll。这时距离同步还有 5 ms，但下一轮仍可能等待 60 ms。若期间再没有本地事件，新消息要等到约第 115 ms 才能被检查。这是时序示例，不是实测分位数。

这次同时改了两处。Redis 在流中写入后发送提示，订阅套接字由 epoll 监听。每次 epoll 等待时间也按距离下次检查的剩余时间计算。下面比较的是两项改动合起来的效果。

## 同机双网关对照

同一台 Linux x86-64 主机，GCC 13.3、CMake Release，Redis 7.0.15，Node.js 18.19.1 和 ws 8.11.0。压测端、Redis 和两个 C++ 网关通过回环地址通信。6 个 WebSocket 连接均分至 A 和 B，固定 A 上一个发送者，按公共频道、单聊、四人群聊的顺序循环发送 32 字节合成文本，相邻发送之间等待 55 ms。群成员 A、B 各两位。统计包含发送者回显，延迟只统计 B 的接收事件。

每轮单独启动服务。每种场景预热 4 条，正式发送 50 条。运行顺序为旧新、新旧、旧新。在同一进程用单调时钟从调用 send 前计时到接收回调开始，统计每轮各场景延迟的第 ceil(n × q) 个有序样本，再取三轮中位数，单位 ms。

| 场景 | 每轮跨网关样本 | P50 旧 → 新 | P95 旧 → 新 | P99 旧 → 新 |
| --- | ---: | ---: | ---: | ---: |
| 公共频道 | 150 | 39.28 → 3.11 | 63.29 → 4.44 | 64.59 → 5.71 |
| 单聊 | 50 | 30.82 → 2.68 | 63.93 → 2.88 | 64.23 → 3.23 |
| 四人群聊 | 100 | 33.44 → 3.26 | 61.29 → 3.86 | 64.78 → 4.74 |

各版本正式测量均发送 450 条、确认 450 条、收到预期的 1,800 次投递，其中 900 次跨网关。客户端核对收件人集合、内容、确认、重复和序号连续性。样本较少，单聊和群聊的每轮 P99 均为当轮最大值。数据只能说明这种轻负载同机环境的表现，不能推算公网时延、峰值吞吐、其他机器的结果或高并发下的尾延迟。

## 只断开订阅

隔离脚本通过专用 Unix 套接字断开临时 Redis 的两条 Pub/Sub 连接，保留命令连接。断开期间三种场景各发 6 条，共 72 次预期投递全部收到。确认订阅数量恢复至 2 后再各发 6 条，另 72 次投递也全部收到。期间 6 条 WebSocket 连接均未断开。这里只模拟通知通道关闭，存储进程故障和主从切换需另测。

## 复现

确保 Linux 上已有可构建项目的 C++ 依赖，PATH 中有 Bash、redis-server、redis-cli、Node.js，且 Node 能加载 ws 8。使用本机空闲回环端口 18554 至 18556。脚本会启动和关闭自己创建的 Redis 和网关，不能指向生产实例。用本次版本的脚本分别传入两个版本的可执行文件。

```bash
set -e
lab=$(mktemp -d)
mkdir "$lab/old"
git archive 7720b72 gateway web | tar -x -C "$lab/old"
for dir in old new; do
  src=gateway
  if [ "$dir" = old ]; then src="$lab/old/gateway"; fi
  cmake -S "$src" -B "$lab/build-$dir" -DCMAKE_BUILD_TYPE=Release
  cmake --build "$lab/build-$dir" -j1
done
bash tests/cluster/latency.sh "$lab/build-new/gateway" loss
for dir in old new new old old new; do
  bash tests/cluster/latency.sh "$lab/build-$dir/gateway"
done
```
