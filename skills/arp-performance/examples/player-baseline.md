# Player 启动基线

从本 Skill 目录传入已发布示例的 `boot.arp.yaml`。采样脚本启动同目录的 `arp_player.exe`。

```powershell
python ./scripts/measure_player.py "<发布目录>/boot.arp.yaml" --runs 5
```

默认使用 `--run-headless`，Window2D smoke 配方可加 `--mode window-smoke`。报告包含每次耗时、median 和最近秩算法的 p95，首次预热单独执行。保存同一机器上相同工作负载的报告再比较。`--max-p95-ms` 配置预算，超出时仍返回报告和 `ARP-PERF-P95-BUDGET`，退出码为 `1`。无效启动清单会返回非零及 Player 的报错。
