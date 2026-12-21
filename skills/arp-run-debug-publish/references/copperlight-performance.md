# Copperlight 性能专项

只在需要性能证据时阅读。先完成[制作与发布](../examples/survivors/README.md)，以下命令从安装版 `arp-run-debug-publish` 根目录执行。`$release` 指向未修改默认配置的独立发布包，`$Workspace` 是另一个可写目录。普通战斗、解释器诊断和满载预算是三种不同的验收。

## 复查固定步优化

打开生成项目的 `assets/scripts/combat.arp`。Enemy 在 setup 中按种类和本局配置计算 base_speed，固定步仍根据实时位置逐步计算方向并提交速度。若项目允许热改速度或种类，要在变更时重新计算，不能沿用旧值。固定角速度和扫掠角度分别由 ENEMY_ANGULAR_SPEED、PROJECTILE_CAST_ANGLE 提供，均按值传入。

每个 Enemy 独占一个 motion。固定步先调用 `body.position_into(motion)` 读物理位置，保存 x、y 后才把 motion 复用为速度向量。不要让其他对象持有此临时向量。受击时只在 flash 变化期间写入精灵颜色，包括归零那一步。若修改受击时长，还要检查变色系数与通道范围。将变色改成多个系统共同写入时，必须先定义谁恢复原色。修改后重新导出，核对移动方向、未受击对象的颜色、恢复后的颜色和每步分配。

在同一脚本中，Projectile 在 setup 创建专属 PhysicsQueryBuffer，每步调用 shape_cast_into 写入全部命中，处理时按索引取得独立的 PhysicsQueryHit。不能在迭代中用同一缓冲区执行嵌套查询。移植到其他宿主前确认其 arp_scene2d 实际注册上述接口。修改脚本后必须重新导出；清单指纹改变时，不能把两份压力回执当作同内容的宿主对照。

直线移动时，Projectile 直接调用 `self.game_object.set_local_xy(self.x, self.y)`，不保存上一帧的 Transform。转向时仍用完整姿态设置位置、旋转与缩放。若在旧安装包中找不到该方法，先对齐宿主与模块版本。time-script /2 可按入口统计反射调用；默认压力负载下每步每个 Projectile 执行一次完整扫掠和一次局部位移提交。

## 持续帧采样

从发布目录采样普通战斗。默认启动音频设备，使用 `--mute` 可在无设备的 CI 运行。

```powershell
python ./scripts/survivors_demo.py profile $release --seconds 8 | Tee-Object profile.log
```

一秒预热后记录呈现帧间隔、主循环耗时、已完成 GPU 时间戳和核心、物理、GPU 内存。`samples` 或 `gpuSamples` 为零时退出失败。`frameP95Ms` 和 `frameP99Ms` 用于比较同一机器上的改动。正式压力预算使用宿主 `--stress` 的独立试验。

## 固定步解释器诊断

在本 Skill 根目录执行。输入为已移动的独立封包，输出须在封包外且尚不存在。

```powershell
python scripts/survivors_demo.py time-script "$release" --output "$Workspace/script-time.json"
```

固定为 Vulkan、Interpreter、1920×1080、种子 42、1000/2000/3000 对象。预热 1 秒后采样 7 秒。成功退出 0，回执类型为 `arp.copperlight-vm-timing/2`，**不产生 passed**。核对 hostSha256、manifestSha256 以及 fixedSceneWork.visits。修改脚本后重新发布并使用新输出路径。反例：加 `--seconds 2` 应拒绝并报告 ARP-STRESS-FIXED-WORKLOAD。

先看 entryMsPerStep，按入口总耗时降序列出完整函数 ID。例如找到以 /Projectile.on_fixed_update 结尾的 ID，再在 vmTiming.entries 查同一 ID。用该行 entry.visits 除以 fixedSceneWork.visits 得到每步调用数，分别比较 bytecode 与 reflection 的 nanoseconds。脚本内部调用归入当前入口；同步重入 VM 单独计入新入口。不要再加一次全局 msPerStep。各行调用数和时间按类别必须与总数精确相等，否则报 ARP-STRESS-VM-ENTRY-TOTAL。旧 /1 报告没有分项，不能据此推断哪个脚本慢。

看 msPerStep（每步独占经过时间，不是 CPU 线程计时），再用 vmTiming 各项 visits 除以固定步数核对调用密度。outside 包含场景遍历、原生组件和进入 VM 之前的回调准备；entry 是入口校验、参数与帧准备及返回清理；bytecode 包含解释、字段读写、实参准备和脚本内部调度；reflection 是显式反射函数、构造和属性调用；host 是注册函数和模块回调。子调用和重入时间不再计入父段。五项合计不能重复加到 fixedSceneWork 上。

缺字段、类型错误或总耗时不符时检查 ARP-STRESS-VM-PHASE、ARP-STRESS-VM-TOTAL 和宿主版本。ARP-STRESS-MIXED-TIMING 表示诊断与正式验收数据混在一起。短测包含计时开销，不交给 compare-stress；必须另跑下节正式验收。

### 按脚本入口对照

保留上面的第一次短测。用同一封包重测噪声，或用相同密封资源、更新过的项目宿主重测。每份报告写到新路径。

```powershell
python scripts/survivors_demo.py time-script "$release" --output "$Workspace/script-repeat.json"
python scripts/survivors_demo.py compare-script "$Workspace/script-time.json" --after "$Workspace/script-repeat.json" --output "$Workspace/script-change.json"
```

退出 0，输出 `arp.copperlight-vm-comparison/1`，不含 `passed`。先核对两个宿主哈希和 `summary.steps`。再看 `entries`，按第二次的每步耗时降序排列。各指标含 before、after 及 delta（后减前）。默认负载下 `arp-fn:survivors/Projectile.on_fixed_update` 的 callsPerStep 应当两次均为 2000。调用密度变化时，分开看 msPerCall 与 msPerStep；entry、bytecode、reflection、host 为每步毫秒数，已经计入 msPerStep。summary.allocationsPerStep 统计整个固定场景，并非某个入口。

只有 `callsComparable` 为 true 才按相同回调密度比较。否则先查 `changedCallsPerStep`（每步平均调用数变化的入口），再查 `populationMismatches.before/after`（缺失或总调用数不等于固定步数乘以对象数的入口）。默认每步 Enemy 1000、Projectile 2000、ExperiencePickup 3000。两次都少跑同一批回调也不可比。此时仍输出诊断，不能将耗时下降解释为同负载提速。此核对不证明逐步顺序、回调内部工作量或正式压力通过。

再检查 `shapeCastsComparable`。time-script 和 stress 从物理世界取 `shapeCastWork`（版本 1），采样期固定更新中的每步最少、最多都应为 2000 次成功扫掠，total 应等于 2000 乘以固定步数。缺少记录时用匹配的新版宿主重跑，历史报告比较会标记 false。负例：仅在一份报告副本中把 minPerStep 改为 1999，保持总数不变，重复上面的比较命令应拒绝并报 `ARP-STRESS-SHAPE-CAST-WORKLOAD minPerStep`。真实计数不符时检查是否提前返回、重复调用或漏查，修复项目后重新发布采样；不要修改原始证据。这是全场计数，不能证明每个对象的命中内容。

检查反射开销时，对照同一入口的 `reflectionCallsPerStep` 和 `reflectionNsPerCall`。前者是每步显式反射调用次数，默认压力场景下 Projectile 为 4000；后者是反射段总纳秒除以调用次数，任一轮无调用时为 null。这里计入参数转换及被调用的原生方法，不能当作纯反射开销。即使回调数一致，若反射调用次数变化，也要核对查询和位移等操作是否仍完整执行。

反例：将 `--after` 改指生成的 script-change.json，必须拒绝并报告 ARP-STRESS-VM-RECEIPT。只有两份 /2 原始短测可以对照。清单不同报 ARP-STRESS-MANIFEST-MISMATCH；入口集合不同报 ARP-STRESS-VM-ENTRY-MISMATCH。检查项目和宿主版本，重新采集同一工作量的两份报告，不要改写哈希或补零。

## 独立发行压力验收

先在没有音频端点的机器上加 --mute 验证普通战斗，正式压力场景单独开启。固定开发包版本、构建类型、机器与负载。不要同时运行捕获工具、编译或其他图形负载。以下命令使用已移动的发布目录及新的可写记录目录：

```powershell
python scripts/survivors_demo.py profile "$release" --seconds 8 --mute
python scripts/survivors_demo.py stress "$release" --output "$Workspace/combat-stress.json"
```

普通战斗应报告 gameplaySource、contentSource、shaderSource 均为 SealedBundle，scriptExecution 为 Interpreter，renderPath 为 RenderGraph，samples、gpuSamples、physicsBodies、maxInstances、maxDraws 均大于零。检查 kills 及 catchupDebtSeconds 和拒绝生成数；不要用 --fixed-step 的 20 帧 smoke 数据作持续帧证据。

正式验收只用 MinGW Release 导出的包。脚本固定 Vulkan、Interpreter、RenderGraph、1920×1080、种子 42、静音和临时存档目录。默认 game.yaml 的压力负载是 1000 个敌人、2000 个投射物、3000 个拾取物，预热 30 秒后采样 180 秒。退出码 0 且 JSON `passed=true` 才算通过：完整采样、有 CPU 和 GPU 样本、对象数相符、frameP95Ms ≤ 16.67、frameP99Ms ≤ 33.33、宿主 performanceAcceptance=Passed。静音不验证设备回调。

- `arp.copperlight-stress/3` 保存宿主与封包清单的 SHA-256、stressRun 和各段工作量。指定输出应为发布目录外的新文件；省略 --output 只打印 JSON。预算超限保留 `passed=false`，报 `ARP-STRESS-BUDGET`。改动脚本或资产后重新发布，用新文件名复跑，比较相同机器和工作负载。
- `packetWork` 下分 `packetPlanWork`（绘制计划）、`packetPublishWork`（状态和事件发布）、`packetBuildWork`（消费、排序和组包）。三者 visits 各自等于父段，耗时、分配和线程计数之和均不得超过父段。`ARP-STRESS-PACKET-COUNT` 或 `ARP-STRESS-PACKET-TOTAL` 表示证据不一致，使用同版工具和宿主重新采样。
- `threadCpuMsPerVisit` 按每段 visits 折算 Windows 主线程 CPU 毫秒，用 `fixedSceneWork` 对照同名的 msPerStep。cpuP95Ms 仍是主循环经过时间。若遇到 `ARP-STRESS-THREAD-CPU` 系列错误，核对 Windows 宿主是否同版、threadCpuSource 是否为 Win32.GetThreadTimes，所有阶段是否有完整计数。不要以经过时间替代缺失值。
- 若 `threadCpu100ns` 为零，折算时间及其差值返回 null，改看 `threadCyclesPerVisit`。来源必须为 `threadCycleSource: Win32.QueryThreadCycleTime`；缺少计数、固定步周期为零或子项总和超过父项时拒绝报告。周期只在同机、同功耗配置下辅助对比，不换算为毫秒。
- 排查时先看 cpuP95Ms、gpuP95Ms、maxDraws、catchupDebtSeconds；对 gameplayWork（逻辑与物理）、extractWork（提取）、packetWork（绘制计划和提交数据）、submitWork（渲染及呈现）分别计算 totalMs / visits、allocations / visits。分配计数取自全局分配器差值，可能包含并发工作；各段平均值不能相加替代帧分位数。
- gameplayWork 的内部明细按变步与固定步分别统计，不能再加到外层总量中。variableWork 含输入写入、变步场景及推进时钟。stepPrepareWork 含瓦片驻留与刚体步前处理，fixedSceneWork 含组件调度、脚本及其同步调用，physicsStepWork 是物理世界步进，bodySyncWork 是结果回写，stepEventsWork 含事件派发和状态刷新。脚本直接调用形状查询计在 fixedSceneWork，不能仅凭此段慢就断言是解释器耗时。
- 查看 JSON 的 stepsPerUpdate 和 msPerStep。前者接近 4 且 catchupDebtSeconds 上升说明模拟在追赶，后者按**实际执行的固定步数**折算。一次更新可能没有执行固定步；不要用呈现帧数除固定步总时间。遇到 `ARP-STRESS-STEP-COUNT` 或 `ARP-STRESS-STEP-TOTAL`，检查计数和嵌套总量，确保宿主与 Skill 同版后重新导出。
- 反例：`python scripts/survivors_demo.py stress "$release" --seconds 8` 应立即拒绝并报告 `ARP-STRESS-FIXED-WORKLOAD`。短测用 profile。出现 `ARP-STRESS-WORKLOAD` 时按字段检查 Release 构建、负载和采样是否结束；`ARP-STRESS-SOURCE` 要核对封包、Interpreter 和已完成帧时间源。缺少有效证据不生成回执。

仅改宿主或 SDK 时，在同一台机器、同一驱动和工作负载下保留两次完整回执：

```powershell
python scripts/survivors_demo.py compare-stress "$Workspace/before.json" --after "$Workspace/after.json" --output "$Workspace/change.json"
```

先看 `summary.stepsPerUpdate`。追帧时一次更新会执行多个固定步。对照 `fixedMsPerStep` 和 `fixedMsPerUpdate`：前者是五个固定阶段合计的平均单步成本，后者是每次更新实际承担的固定阶段成本。若后者下降、前者不变，先检查步数，不能推断单步执行变快。对应的 `fixedAllocationsPerStep` 和 `fixedAllocationsPerUpdate` 是分配次数，不是字节数。用 `phases` 定位变化最大的阶段。

`unattributedGameplayMsPerUpdate` 与 `unattributedGameplayAllocationsPerUpdate` 是 gameplayWork 扣除变步和五个固定阶段后的每次更新余量，不包含提取、绘制计划和提交。计时余量在序列化精度内按零处理。以上均为诊断均值，验收仍看 `afterPassed` 和帧 P95/P99。

用 `serialComparable` 检查两次运行各自的变步、提取、组包和提交是否与更新次数对齐。对齐时，`summary.nonFixedMsPerUpdate` 为这四段每次更新合计的平均毫秒数，`summary.oneStepSerialMs` 为其加上一个平均固定步的成本。它是按一步折算的诊断值，排除未归因余量和 GPU 时间，不能预测帧分位数。任一轮不对齐，两项返回 null；此时分别比较 phases 中的 visits 与 msPerVisit。

成功返回 `arp.copperlight-stress-comparison/3`。先看 `beforePassed` 和 `afterPassed`，再看 `summary` 和各段 `phases` 的 `msPerVisit`、`allocationsPerVisit`。两份均为 /2 或 /3 时 threadCpuComparable=true，才会提供 threadCpuMsPerVisit 对照；与 /1 对比只报告共有字段。两份均为 /3 时 packetComparable=true，才有绘制子阶段对比。delta 为后值减前值。退出 0 只说明对比完成，不能替代正式压测。更换资产或脚本后用不同清单的报告对比应报 `ARP-STRESS-MANIFEST-MISMATCH`；请在相同清单上重测两版宿主。缺少完整步骤统计的旧报告也必须重测。
