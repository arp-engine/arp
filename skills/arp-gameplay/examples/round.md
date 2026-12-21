# 回合事件与存档

在本 Skill 目录运行 `./tools/arp_gameplay_flow.exe --pending deliver`，原接收者应得 12 分。改为 replace 或 expired 后，两个接收者均为 0 分。full 返回 CORE-POOL-CAPACITY，先注销再登记。修改 [pendingReward](gameplay.cpp) 中的 award 可改变得分；编辑和重新发布独立工程见原生 SDK 的 gameplay 模板。

从安装版 arp-gameplay 目录执行。工作区应已存在，选未使用的存档路径。包内工具自带测试输入，不需要项目模板或其他 Skill。

```powershell
./tools/arp_gameplay_flow.exe --check
./tools/arp_gameplay_flow.exe --save "$Workspace/Round Score.yaml" 37
./tools/arp_gameplay_flow.exe --resume "$Workspace/Round Score.yaml"
```

1. --check 返回 JSON，预期 starts=1、enables=2、disables=2、destroys=1、uiTicks=2、liveTimers=0、phase=Cleared、points=12。流程为 Waiting → Begin → Playing → Finish → Cleared；游戏暂停期间 UI 计时继续。第二次派发才更新分数。
2. --save 首行是本次玩法结果，末行 committed=true、points=37。--resume 在新进程中创建 Results 场景，输出 scene=Results、points=37。改为 83 再运行两条命令，结果应随之改变。传 0 返回 ARP-ROUND-POINTS，不写入。
3. 使用测试副本将 contractVersion 改成 2，读取或再次保存均应报 ARP-SAVE-UNSUPPORTED-CONTRACT，文件不变。目标场景不是 Results 报 ARP-ROUND-SCORE-INVALID，缺文件报 ARP-FILE-MISSING。恢复正确版本的原件后再读。

查看 [项目源码](gameplay.cpp) 的 checkContracts：错误预算拒绝更新；单事件容量拒绝第二个事件；重复状态规则和越序事件不改变状态；计时事件容量溢出拒绝整步。要在自己的 gameplay 项目复现，修改 runRound 中组件上限 5 为 4、队列容量 2 为 1、Begin 事件为 Finish，或把计时事件上限 2 改为 1，每次只改一项并重建。分别在首次更新、恢复投递、状态转换、时间推进处失败。按 [运行契约](../references/runtime.md) 排查后还原。命令行等待只用于冷路径，游戏循环应跨帧收取结果。

## 从旧档继续结算

只用测试路径。--save 从零开始一局，替换已有合法记录；--resume 只读；--continue 必须先读到合法记录，再通过新一轮的事件加分并提交。

```powershell
$slot = Join-Path $Workspace "Progress.yaml"
./tools/arp_gameplay_flow.exe --save "$slot" 83
./tools/arp_gameplay_flow.exe --continue "$slot" 14
./tools/arp_gameplay_flow.exe --resume "$slot"
./tools/arp_gameplay_flow.exe --continue "$slot" 9999
./tools/arp_gameplay_flow.exe --resume "$slot"
```

第二条输出三行 JSON：旧 Results 场景恢复 83，新 Round 在 RoundCleared 事件后达到 97，最后 committed=true、points=97。把 14 改为 7 并从第一步重跑，预期 90。第四条触发 ARP-ROUND-TOTAL-LIMIT，最后读回仍是溢出前的值。只有进程成功且收到提交回执才能判为已保存。

移植时只把通过校验的数据交给下一场景。不要保留旧场景的组件、计时器或对象指针。VersionedYamlStore::saveIfUnchanged 接收 load 返回的原始字节作为快照；不要重新序列化旧档。若发生 ARP-FILE-PRECONDITION-CHANGED，重新读取后由游戏决定如何合并，不能自动重放未确认的奖励。此检查不是跨进程文件锁，检查至替换之间仍有竞争窗口；同一存档应由单一写入者管理。
