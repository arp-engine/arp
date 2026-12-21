---
name: arp-network
description: Build ARP project networking using TCP and HTTP. Connect two local game clients, send versioned inputs, synchronize authoritative snapshots, diagnose disconnects, and test reconnects.
---

# ARP 游戏网络

查询房间状态用 [HTTP 单次请求](examples/room.md#http-房间查询)，在本包执行 `./tools/arp_room_sync.exe --http room`。先分辨传输错误、HTTP 响应和快照错误，再决定是否更新本地状态。

查断线重连后重复移动或不同步，运行本包的 `python scripts/match.py --trace`，按[房间回放](examples/room.md)对照重连前后的序号和位置。只验证本机回环与同一房间进程存活时的重连，不支持凭此恢复已退出的服务端。

本机双人联机、状态同步、断线重连从[双客户端示例](examples/room.md)开始。在包内执行 `python scripts/match.py`，先核对两个客户端和服务端的状态。修改游戏时对照[连接与消息契约](references/room.md)和[原生代码](examples/network.cpp)，先定消息版本、玩家身份、序号和预算，再将输入与已确认状态接到项目。用[原生 SDK](../arp-native-sdk/SKILL.md)的 network 模板可直接构建自己的宿主。

输入：本机动态端口、玩家槽位、移动或查询命令。输出：进程退出码、逐行 JSON 快照和标准错误诊断。本流程仅限 Windows 原生项目和 IPv4 回环，不含跨机发现、远程身份认证、加密或主机迁移。不要把本地槽位编号当作用户认证。

用[HTTP loopback 示例](examples/http-loopback.md)核对 ARP 网络层的路由、响应和错误语义。在受支持的 ArpScript 宿主内导入 `arp_network`，从 `NetworkRuntime` 创建并关闭服务。取得成功的绑定结果以后再发请求。
