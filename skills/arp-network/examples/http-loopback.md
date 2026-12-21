# HTTP loopback

在已安装的 skills/arp-network 目录执行：

保留 tools 中的 libwinpthread-1.dll。出现 ARP-HTTP-START 时先核对可执行文件和同包运行库，不依赖开发机 PATH。

```powershell
python ./scripts/http_routes.py ./tools/arp_http_server_example.exe
& ./tools/arp_network_http_server_loopback_smoke.exe
```

第一条启动独立的 ARP HTTP 服务端，使用临时本地端口。外部测试客户端应输出 `{"statuses":[200,200,200,404,405]}`。GET /health 返回 healthy，GET /users/a%2Fb 保持参数原始编码，POST /echo 回显请求体。GET /missing 返回 404，GET /echo 由于方法不匹配返回 405。第二条验证分块、HEAD 等请求，成功退出码为 0。

修改安装包附带的 examples/http_server.cpp 时，同时调整 Server::route 注册和 async_next_request 的分支，使用 ARP::Game 编译。先注册再 start，等 local_endpoint() 给出实际端口；每次响应都关闭连接。程序参数 --port 0 --duration-ms 10000 表示分配临时端口、运行 10 秒，--port 65536 应以退出码 2 拒绝。需要持久连接时改用[项目会话](room.md)。[ArpScript 服务模块](http_server.arp)仅用于已注册 arp_network 的 Interpreter 宿主，此处的 C++ 验收不验证脚本宿主。
