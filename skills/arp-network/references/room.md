# 双人同步契约 room/v1

项目级 C++，链接 ARP::Game。ARP 提供 socket、事件派发、HTTP 消息与会话，项目定义玩家、移动和快照语义。以下不是引擎内置的联网玩法，也不表示 Interpreter 自动导入网络模块。

## 生命周期

1. network/socket_runtime.h 的 SocketRuntime 必须先于套接字创建并验证 valid，最后销毁。network/io_context.h、network/io_service.h 负责事件队列。一个 worker 运行 service()->run()，所有者线程 dispatch() 执行回调。游戏帧仅处理已就绪的完成事件，使用独立 IO 线程时向玩法线程传递不可变快照。示例 Dispatcher::until 仅适用于命令行。
2. network/socket.h 和 network/transport.h 提供 tcp::socket<ipv4>。服务端 open、bind(endpoint::localhost<ipv4>(0))、listen，读取 local_endpoint().port() 后才允许客户端 async_connect。每次 async_accept 使用独立的稳定 Peer 对象；两个槽位分别绑定连接，最多接收 16 次，整个示例服务 120 秒截止。客户端一次连接或请求等待不超过 5 秒。
3. network/http/message.h 和 network/http/session.h 提供 Request、Response、Session。一条持久连接一个 Session，严格请求后等响应，再发下一条。不得并行读、流水线发送或持有回调内借用的消息。服务端解析上限是 1024 字节头、16 项头字段、64 字节体和 2048 字节缓冲。请求验证开启。只需普通短连接路由时可使用 network/http/server.h 的 Server，见[HTTP 示例](../examples/http-loopback.md)。
4. 服务端按 dispatch 顺序串行应用输入，客户端通过 state 主动拉取最新状态。断线只清在线位，保留坐标和最后确认序号。重连必须等旧连接已被释放，先 join 取得快照，再发送下一条输入。未收到确认时不能盲目重放。只在同一服务进程存活期间保留状态。
5. 正常退出用 leave，处理完最后一次异步写后 async_close，保留 peer、缓冲、会话和 context 到关闭回调完成。最后 shutdown、join 工作线程，再析构套接字和 context。传输异常时停止该连接上的新请求。服务端重启后必须丢弃旧房间的序号。

## 消息

HTTP/1.1，非空请求和成功响应使用 application/octet-stream。二进制字段按 core/encoding/binary_stream.h 读写，小端，无填充，不直接传 C++ 结构体。

| 请求 | 请求体 | 成功时的状态变化 |
|---|---|---|
| POST /v1/join | u8 槽位 1 或 2 | 绑定当前连接，设置在线位 |
| POST /v1/move | u32 序号，u8 方向 1 左或 2 右 | 只操作当前连接的玩家，序号必须恰为上次加一，坐标移动一个单位 |
| GET /v1/state | 空 | 不变 |
| POST /v1/leave | 空 | 清除在线位，响应后关闭 |

HTTP 200 的 16 字节快照：u8 版本 1、u32 revision、u8 online、玩家一的 u32 sequence 和 u8 x、玩家二的 u32 sequence 和 u8 x。online 的低两位各表示一个槽位。每次加入、离开、意外掉线或接受移动增加一次 revision；拒绝请求不增加。每人最多 1000000 步，x 范围 0..100。客户端完整校验版本、长度、序号单调性、位移与步数的奇偶和范围、在线位变化与 revision 差值后才替换旧状态。

## 诊断

| 结果 | 含义与处理 |
|---|---|
| ARP-NET-LISTEN / CONNECT | 检查服务已启动、端口取自当前进程且连接次数未耗尽 |
| ARP-NET-OCCUPIED | 该槽位仍在线。等待退出或更换槽位 |
| ARP-NET-SEQUENCE | HTTP 409。重复、跳号或超出步数上限；先读回最后确认的输入，不能把拒绝当作移动成功 |
| ARP-NET-BOUNDARY / DIRECTION | 越界或方向非法。只发送有效输入，不发送目标坐标 |
| ARP-NET-ENVELOPE / ROUTE / SIZE / VERSION | 检查方法、类型、路由、精确长度和版本。协议不匹配时停止，不猜测兼容格式 |
| ARP-NET-REVISION / DISPLACEMENT / SNAPSHOT | 快照回退或与已确认状态不一致，保留旧值并断开 |
| ARP-NET-PARSE / WRITE / SEND / DISCONNECTED / TIMEOUT | 区分解析、写入、对端关闭与截止时间；服务端在 stderr 输出涉及的 slot。客户端被动空闲时要等下一次请求才发现主机离线 |

仅验收本机可信进程。无身份校验、跨机通信、持久存储、预测回滚或实时推送保证。不可直接将该监听地址改为对外开放地址用于发行。
