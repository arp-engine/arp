# 原生热点

Copperlight 的 time-script 和 stress 新报告都含 `shapeCastWork`（version 1）。在固定场景更新前后取同一物理世界已完成的形状扫描计数差值，不含预热。要求 `minPerStep == maxPerStep == 2000`，且 `total == 2000 * fixedSceneWork.visits`。零命中也算一次。比较报告中 `shapeCastsComparable` 为 false 时，至少一份历史报告没有这种证据，需要重跑两版才能对照查询量。它与脚本回调次数、CPU 时间和命中数是不同指标。

Windows x64 的 `arp.native-hotspots/1` 输出在新目录的 profile.json。先核对 imageSha256 和未剥离的宿主，再核对 stdout.txt、stderr.txt 和 exit_code。primary_thread_id 是采到指令的线程中累计周期最多的线程，可能并非主线程。thread_cycles 不能按固定频率折算时间。hotspots 按该线程指令地址自采样次数降序排列，包含启动和退出，不是调用栈累计时间。raw 保留线程、地址、符号及样本数；外部模块按 DLL 汇总，不能直接推断具体锁或调用者。检查 errors 和样本量，严重丢样时不作结论。

ARP-PERF-PE：核对 x64 PE32+；ARP-PERF-NM 或 ARP-PERF-SYMBOLS：指定同工具链 nm.exe 或重建带符号的程序。ARP-PERF-CYCLES：未取得可用的线程周期，延长测试并核对系统权限。ARP-PERF-CHILD：先独立执行原命令检查运行时资源与参数。报告含本机路径和命令行，勿传密钥，分享前脱敏。

# 固定步对照

先分清「每步」和「每次更新」。在 Copperlight 当前串行主循环中，检查同一份 /3 回执的 variableWork、extractWork、packetWork、submitWork 的 visits 都等于 gameplayWork.visits 且大于零。将这四段 totalMs 相加再除以更新次数，得到已计量的非固定步平均开销。不要再加 gameplayWork（包含 variableWork 和固定步）、packetWork 的子段或 GPU 时间。

例：这四段分别用时 1.586、6.020、8.585、0.771 ms/更新，合计 16.962 ms。若目标是持续 60 Hz，这些阶段的平均开销已经用完预算，应同时检查提取、发布与组包；仅减少解释器耗时无法在其余开销不变时达到目标。固定步另用五个同级阶段的总时间除以实际步数，乘以 stepsPerUpdate 才是每次更新的平均固定开销。不要把追赶时的四步当作稳态一步，也不要用均值推算 P95 或 P99。若项目让逻辑和显示并发，改用各线程实际时间线检查重叠，不能直接相加。

已有 compare-stress 对照报告时，先检查 `serialComparable`。为 true 时可直接读 `summary.nonFixedMsPerUpdate` 和 `summary.oneStepSerialMs`。后者只加一个固定步，不含未归因余量。两项为 null 时按各阶段访问次数分开排查，不要补零。若单个固定步和四段非固定开销分别就超过预算，两边都需要独立优化。

输入为同一机器上两轮完整的 `arp.copperlight-stress/3` JSON。没有完整采样、无完成帧计时或只测了普通战斗，就不能作压力比较。记录操作系统、CPU、GPU、驱动、编译配置。核对 stressRun 的宽高、种子、三种对象数、预热和采样秒数。只改宿主时 manifestSha256 应一致；切换脚本时重新发布，记录清单差异，排除工作量变化。不要修改封包中的文件。

`packetWork` 包含三段，按各段 totalMs / visits 比较，不能重复累加。`packetPlanWork` 负责精灵验证、排序、剔除和分批；`packetPublishWork` 负责绑定图集版本、匹配对象身份及发布完整状态和生命周期事件；`packetBuildWork` 负责 RenderWorld 消费、代理排序和最终精灵包。发布慢时核对切换图集的批次数和对象增删量，组包慢时检查代理数量和资源保活；`submitWork` 才包含图形提交。/1 和 /2 没有三段明细，不能用外层总量推算。

Windows /2 和 /3 的 `threadCpuSource` 应为 `Win32.GetThreadTimes`。各段的 `threadCpu100ns` 是主线程内核态与用户态合计的累计计数。`threadCpuMsPerVisit.fixedSceneWork` 是该计数除以 10000 再除以固定步数，和 `msPerStep.fixedSceneWork` 比较。前者高时检查脚本和原生调用本身；仅后者高时检查同步等待和调度。差值不能单独证明某种等待的原因。短阶段可能因计时粒度为零或高于经过时间，不要逐次相减、截零或当成 GPU 等待。`cpuP95Ms` 是主循环经过时间的分位数，不是线程 CPU 时间。/1 没有此计数，不能补零比较。

若累计时间计数为零，平均值与涉及该值的差值为 null。此时用 `threadCycleSource: Win32.QueryThreadCycleTime` 的 `threadCyclesPerVisit` 检查同机、同功耗配置下各段主线程开销。该值是 `threadCycles` 除以实际访问次数，不按标称频率推算时间。不同计数源分别检查父子关系；固定场景周期累计必须非零。

1. 先看 frameP95Ms、frameP99Ms、cpuP95Ms、gpuP95Ms 与 catchupDebtSeconds。帧时间下降而积欠上升可能意味着模拟进度不足。报告 `passed=false` 仍可用于诊断，不能当作发布验收成功。
2. 检查 `stepsPerUpdate`，它是采样窗口内完成的固定步数除以更新次数，分母不是呈现次数。旧回执缺少此字段时只能比较外层 gameplayWork、extractWork、packetWork、submitWork，不能假定每次更新执行一步。
3. 用各段 `totalMs / visits` 和 `allocations / visits` 对照。变步用 variableWork；固定步用 msPerStep 中的步前准备、场景更新、物理、刚体回写和事件。不同窗口的累计量不能直接相减。逐段检查一次只修改一个因素，记录性能和内存变化，再通过同一输入回放检查场景状态和画面。
4. 场景固定更新占主导时，先看脚本热循环内的临时对象、反射访问、物理查询与重复变换。可以让组件独占不可变查询参数和可重用的向量；可变对象不能跨实例共享，查询跨帧留存引用时也不能复用。缓存局部姿态须有唯一写入者，改向、重建与外部写入必须同步或失效。保留碰撞、事件、资源和时钟语义。

5. 若 `extractWork` 的分配数随对象数增长，检查快照的消费者。C++ 宿主使用 `SceneSpriteExtractor` 时，它按快照的对象顺序和世界变换读取当前组件；可用 `scene.extractTraversalSnapshot({maxObjectsIncludingRoot, false})` 省略每节点的 `componentIds`。提取前检查 `snapshot.ok()`，快照与提取之间不可修改场景。需要按 ID 重建绑定、序列化或比较组件列表时必须保留默认 `includeComponentIds=true`。两个模式都计算世界变换，都不能越过节点预算。
6. 场景按 `Scene::structureRevision()` 复用调度顺序。增删对象或组件、重挂父节点、调整顺序会失效。变换、启停不改变成员顺序，调度仍实时检查激活状态和预算。新挂载的组件下一轮才进入生命周期，待销毁组件本轮即不再执行更新。仅同一场景生命周期内可按此版本复查借用列表，不能用它判定画面缓存是否有效。分别按每次更新和每个固定步对比 variableWork 与 fixedSceneWork，不要用呈现帧数代替步数。

## 连续提取与显示

原生 2D 宿主在同一帧读取当前精灵时优先用 `extractor.extractLive(scene, nodeLimit, &tiles.items())`。返回 false 时读取 `extractor.diagnostic()` 并停止该帧提交。Scene 按结构版本复用遍历顺序，每次重算世界变换和激活状态，然后按原组件顺序提取。数量上限包含根和非激活节点。自定义只读提取可用 `scene.visitRenderObjects(nodeLimit, visitor)`，回调接收 `const GameObject&` 和 `const Transform&`，返回 true 继续、false 中止。不得修改场景或跨回调持有借用引用。

需要保留层级、组件 ID 或比较不同帧时，用 `auto snapshot = scene.extractTraversalSnapshot({nodeLimit, false});` 保存第一份仅含变换及层级的快照；要含组件 ID 则将 false 改为 true。后续帧复用其节点容量。以下步骤在同一场景线程执行，`tiles` 已通过 Resource 完成加载、驻留和当前帧提取。没有瓦片时省略第三个参数。

```cpp
if (!scene.refreshTraversalSnapshot({nodeLimit, false}, snapshot))
    throw std::runtime_error(snapshot.diagnostic().message.c_str());
if (!extractor.extract(scene, snapshot, &tiles.items()))
    throw std::runtime_error(extractor.diagnostic());
if (!plan.build(resources, extractor.items()))
    throw std::runtime_error(plan.diagnostic());
```

刷新会替换内容，旧节点引用随即失效。把节点预算降到不含根节点的数量，应该得到 `TraversalBudgetExceeded` 和空节点列表；恢复预算再刷新。第三个参数是独立的前置精灵列表，不能传 `&extractor.items()`（`ARP-2D-EXTRACT-PREFIX-ALIAS`）。预算要覆盖前置项、场景精灵、字形和粒子之和。提取失败列表为空，不能沿用上一次的绘制包。仍由绘制计划检查跨列表 ID 唯一性、排序和图集版本。

对照 `packetBuildWork` 时保持相同视图、生命周期事件和插值模式。未裁剪的 RenderWorld 仍维护对象身份和包围盒，首次启用视锥裁剪才构建空间树；单列首次裁剪开销与后续稳定帧。显示时间前进不一定改变场景版本，不能据此跳过显示更新、生命周期确认或资源保活。不要通过禁用裁剪或绕过 RenderGraph 达成绩效指标。

## ArpScript 固定更新

先用项目回放核对每步的脚本实例数、物理查询数和事件结果。脚本内调用的同步物理查询算在 `fixedSceneWork`，不属于后续 `physicsStepWork`。单独测到的查询时间已经包含在调用它的脚本中，不能再次相加。

区分实际分配次数、峰值字节数和脚本配额。Interpreter 对已验证的直接原生方法调用可以省掉临时绑定对象，但仍为绑定和参数保留逻辑配额。分配数下降并不等于可以降低脚本内存上限。比较时保留同一指令和内存预算；遇到 `script memory quota exceeded`，记录触发的组件、钩子、调用参数及同时存活的脚本数据，缩小复现到相同宿主的单次调用。不要切换到无配额宿主代替验证。

热循环优先读取明确声明的字段，区分 `object.local_transform` 这类值属性和 `object.set_local_transform(value)` 这类方法。只需要一次调用时直接调用，不把绑定方法保存到接收者自身。检查组件失效后的 `ARP-SCRIPT-COMPONENT-STALE-INSTANCE`，跨场景重新按身份解析，不复用失效实例。

按值传参的组件可以复用实例内的临时对象。例如声明字段 `steering: Vec2`，在组件 setup 中执行一次 `self.steering = Vec2()`。以下片段放在固定步内，dx、dy 是当前步求得的速度，body 是已初始化的 RigidBody2DComponent：

```python
var velocity: Vec2 = self.steering
velocity.x = dx
velocity.y = dy
if not self.body.set_velocity(velocity, 0.0):
    raise "GAME-VELOCITY-REJECTED"
```

该接口按值复制速度。不能把会被异步保留、入队或返回给其他调用方的可变对象当作临时对象。按实例初始化会增加常驻数据，同时检查脚本内存上限、峰值和每步分配。若同一组件是精灵颜色的唯一写入方，可仅在变色期间调用 set_tint，但计时归零的那一步仍要写回原色。用未受击、受击、恢复、恢复后再走一步四个状态核验。

# Interpreter 固定步计时

使用安装版 `ARP::Game` 和 `script/interpreter/vm_profiling.h`。项目持有清零的计数器，将作用域放在希望诊断的同步调用外层，调用结束后读取：

```cpp
arp::script::VmTimingScope::Totals totals{};
{
    arp::script::VmTimingScope timing(totals);
    // Run the project's normal scene.fixedUpdate(options) here.
}
// totals.outside.visits counts scopes, not frames.
```

每项含 visits 和 nanoseconds。outside 表示作用域中未进入 VM 的部分；entry 为 VM 入口和退出；bytecode 包含指令执行、字段与参数操作；reflection 为显式反射调用；host 为注册函数和模块回调。各段按经过时间独占统计，包含计时成本；不要当作 CPU 周期、帧分位数或整帧预算。用同一个 Totals 可累计多个步，除以 outside.visits（非零）得到每步用时。

只在作用域所在的线程生效。计数器须比作用域长寿，每个线程单独持有，不要在活动期间清零。嵌套作用域暂停外层，宿主重入只计实际执行的段，异常退出自动恢复。未进入对应调用时 visits 为零。只针对 Interpreter，不推断 AOT、其他线程或异步完成时间。正式验收不创建此作用域。

按脚本入口定位时，使用相同版本的静态 SDK 重编宿主，按 ScriptSession::typedIr().functions 的原顺序一次性准备行表：

```cpp
arp::script::VmTimingScope::Entries rows{&arp::core::defaultCpuMemoryResource()};
for (const auto& function : session.typedIr().functions)
    rows.push_back({function.id, {}});
arp::script::VmTimingScope::Totals totals{};
{
    arp::script::VmTimingScope timing(totals, &rows);
    session.invokeProcedure(entry, arguments);
}
```

重载后重建表并清零总量。作用域内不要修改表或 ID。只有函数索引与非空 ID 都匹配时才记入行表；用每一段 visits 和 nanoseconds 的和对照总量，不一致时拒绝归因，检查模块版本、无 ID 的手写字节码或其他会话重入。outside 不属于任何函数。脚本内部调用归入当前入口，重新从宿主进入 VM 则单独计时。

# arp.sprite-profile/1

采样主体是项目的 Scene2DRenderPipeline。仅支持给定的不可变精灵布局，不能代表混合场景、物理、脚本或 IO。第一次以 rebuild 启动，每帧执行 SpriteDrawPlan::build 和 copyRenderPacket；第二次以 reuse 启动，只在冷阶段构建一次。不要缓存动画变化或资源换代后的旧 packet。输入一致时仅改变这一项。

| 字段 | 含义 |
|---|---|
| warmup、samples | 预热 16 帧后收集指定的 30 至 600 帧。core::FrameTimeStatistics 容量固定，结束后计算最近秩分位数 |
| frameP95Ms、frameP99Ms | 相邻 present 返回之间的墙钟时间，包含帧槽等待、系统调度和垂直同步 |
| cpuP95Ms | 主线程生成数据和提交图的两段墙钟耗时，不含 acquire、present 和帧槽等待；不是进程 CPU 占用率 |
| gpuP95Ms、gpuSamples | GpuDevice::latestGpuTiming() 中 Available、完成序号递增且 scopeId 为 0 的 GPU 时间戳。异步结果可能落后，不能逐帧对齐 CPU 样本 |
| coreLiveBytes、corePeakBytes | core::defaultCpuAllocator() 的当前值和进程内该分配器的峰值；不是系统工作集 |
| gpuLiveBytes、gpuPeakBytes、gpuCapacityBytes、gpuRejections | GpuDevice::memoryStats() 设备分配账本，峰值包含加载。不是进程全部显存或驱动预算 |
| maxDraws | 采样期内 lastDrawCount() 的最大值。它只统计这条 2D 管线，其他 pass 需单独捕获 |

采样期间关闭捕获工具，固定构建、平台、呈现模式、帧数和实例数。delta 为 after 减 before，不按单次差值断定性能提升。脚本按 after 检查 --max-frame-ms、--max-cpu-ms、--max-gpu-ms、--max-core-bytes、--max-gpu-bytes、--max-draws；阈值由项目明确给出，正值，显存预算拒绝即失败。

退出码 0 表示通过，1 表示有预算超限，2 是参数、执行或证据错误。ARP-PERF-WORKLOAD 检查场景组合和版本；ARP-PERF-GPU-UNAVAILABLE、ARP-PERF-NO-SAMPLES、ARP-PERF-LEDGER 要求检查真实设备时间戳能力、完成序号与分配账本，不能用 0、启动耗时或 CPU 帧时间代替。资源预算仅对公开计数器设回归门槛，并不重设设备分配上限。
