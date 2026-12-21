# 检查资源卸载及重载

从本 Skill 目录执行。UUID 对应[样例包清单](minimal-package/manifest.arpkg.yaml)中的材质。

```powershell
& ./tools/arp_package_inspect.exe ./examples/minimal-package 33c5dcdf-4f06-482a-94eb-26baf7c937fb
```

输出包含 `state=Ready`、`dependencyCount=0`，重载代际大于初始代际。也可对自己的自包含原生包运行。验证器会按逆依赖顺序卸载整个包，再重载并报告所选资源的数据。游戏运行时还需处理场景、音频等正在持有资源的消费者。

传入格式有效但不存在的 UUID `aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa` 会返回 `ARP-PACKAGE-RESOURCE-NOT-READY`。包被损坏时先处理原生读取器报告的文件或依赖诊断。
