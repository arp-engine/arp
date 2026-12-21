# 两个客户端与一个权威服务端

## HTTP 房间查询

在安装版 arp-network 目录运行。每条命令都会在本机启动临时服务并发出一次 GET，不需先开房间进程。

```powershell
./tools/arp_room_sync.exe --http room
./tools/arp_room_sync.exe --http missing
./tools/arp_room_sync.exe --http disconnect
./tools/arp_room_sync.exe --http truncated
```

第一条应退出 0，输出 `{"revision":1,"online":1,"sequence":[0,0],"x":[25,75]}`。后三条均退出 1，标准输出为空，不能把失败当作空房间覆盖本地状态。

| 分支 | 诊断 | 修复 |
|---|---|---|
| missing | ARP-NET-HTTP-NOT-FOUND | 已收到 404。改回已登记的房间 ID，不按断网处理。 |
| disconnect | ARP-NET-HTTP-TRANSPORT | 服务端接收后放弃响应。恢复 async_respond 后重新查询。 |
| truncated | ARP-NET-SIZE | HTTP 200 的载荷少了一字节。恢复完整快照，不能补零。 |

[network.cpp](network.cpp) 的 lookup 先注册 /v1/rooms/:id，再从回环监听器读取实际端口。io_service 在工作线程运行，宿主负责 dispatch；响应回调结束前复制消息体。双方完成后调用 stop，继续派发到 stopped。用 room 重试即可回到成功路径。这里只验证同进程、明文 IPv4 回环，不涵盖 HTTPS 或公网。

## 持久连接

**追踪重连。** 在安装版 arp-network 目录执行：

```powershell
$result = python scripts/match.py --trace | ConvertFrom-Json
$result.timeline | Format-Table stage, revision, online, sequence, x, rejected, diagnostic
```

timeline 取自真实子进程的响应和诊断；不加 --trace 保留原摘要。online 是在线槽位的位掩码，2 表示只有第二个槽位在线，3 表示两者都在线。

| 阶段 | 核对内容 |
|---|---|
| move → duplicate → after-rejection | 重发相同序号收到 ARP-NET-SEQUENCE。另一客户端读到的修订号仍为 3，位置仍为 [26,75]。 |
| disconnected → rejoined | 断开后修订号 5、online=2，重连后修订号 6、online=3。两个阶段的序号都为 [1,1]。 |
| stale-after-rejoin → before-resume | 重连后立即重发旧序号仍被拒绝。另一端读回的快照必须与 rejoined 相同。 |
| resumed → closed | 重新取快照后发序号 2，修订号变成 7，位置 [27,74]。两人离开后修订号 9、online=0。 |
| host-lost | 独立的服务端退出测试，客户端报 ARP-NET-SEND 或 ARP-NET-DISCONNECTED，不得发布新状态。 |

在 network.cpp 中查 Room::apply 和 join 的 movement。需要复现错误时发送 repeat；恢复时按最近确认的序号加一，不要按本机发送次数推算。回放不模拟公网或跨机器延迟。

Windows、Python 3.11+。从安装包的 skills/arp-network 运行，不需要其他 Skill、Editor 或引擎源码。

```powershell
& ./tools/arp_room_sync.exe --check
python ./scripts/match.py
```

第一条快速检查协议，输出 ARP-NET-CONTRACT room/v1。第二条启动真实子进程，正常返回 JSON：

```json
{"revision":9,"online":0,"sequence":[2,1],"x":[27,74],"reconnected":true,"hostLoss":true,"duplicate":"ARP-NET-SEQUENCE","players":2}
```

[脚本](../scripts/match.py)只传控制台命令并比对返回值。玩家一向右一步，重复提交同一序号；玩家二向左一步。两端看到同一 revision=4。脚本强制终止玩家一，玩家二查到 online=2，服务端报告 ARP-NET-DISCONNECTED。新进程重入槽位一，保留 x=26、sequence=1；再向右，双方均读到 x=[27,74]。双方离开后核对服务器最终快照，连接关闭的监听端口应失败。另一组进程直接终止服务端，客户端下一次查询必须非零退出，不得返回新快照。

## 手动修改输入

三个 PowerShell 窗口均切到本包目录。窗口一执行：

```powershell
& ./tools/arp_room_sync.exe --host 2
```

读取它打印的端口，在窗口二、三各设置 $port 为该值，分别运行以下两条命令中的一条：

```powershell
& ./tools/arp_room_sync.exe --join $port 1
& ./tools/arp_room_sync.exe --join $port 2
```

逐行输入 right、left 或 state。双方加入后，在窗口二输入 left，窗口三输入 state，应看到 x=[24,75]。再在窗口二输入 repeat，必须返回 ARP-NET-SEQUENCE 且 state 的 revision 和位置不变。最后各输入 leave。--host 指定累计接收的连接数，包含被拒绝者，不是最大同时玩家数。要测重复加入，用 --host 3 并在第三个客户端尝试已占用的槽位，预期 ARP-NET-OCCUPIED。独立反例：`& ./tools/arp_room_sync.exe --join 0 1` 必须以 ARP-NET-ARGUMENT 非零退出。

## 改造成自己的项目

从 network 模板构建后，在项目目录用 `python match.py --exe ./release/MyGame.exe` 重放。将 [network.cpp](network.cpp) 的 Room::apply 映射到游戏规则，Dispatcher 所有者线程接收输入、发布快照。示例客户端是阻塞式命令行，游戏帧内不能等键盘或网络。修改初始位置时同步改两端共享的 Room 默认值、协议测试和脚本预期。新增消息字段时发布新版本并保留旧版本拒绝测试。见[线协议和生命周期](../references/room.md)。
