# 调整粒子爆发

从本 Skill 目录执行。

```powershell
& ./tools/arp_vfx_preview.exe ./examples/burst.yaml
```

[burst.yaml](burst.yaml) 是 CPU 模拟的输入。`capacity` 是粒子上限，`burstCount` 是一次性发射数。`lifetimeSeconds` 与 `stepSeconds` 都用秒，`steps` 决定模拟长度，`seed` 用于复现。样例输出 `spawned=8`、`retired=8`、`alive=0`。

将 `burstCount` 改为 `17` 并保持容量为 `16`，应收到 `ARP-VFX-PREVIEW` 诊断和非零退出。模拟输入为 `arp.burst-preview/1`，正式粒子资源使用 `particle.effect/v1` 契约。安装工具当前交付 CPU 调参入口。
