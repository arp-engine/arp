# 项目宿主玩法契约

## 核对脚本实际引用

在 Windows 安装版 arp-gameplay 目录运行。查询引擎提供的符号、宿主注册的模块和当前脚本的编译引用，需要三个不同的证据：

```powershell
python scripts/api.py modules --host reflection
python scripts/api.py modules --host mixed
python scripts/api.py usage --script examples/logic.arp
python scripts/api.py usage --script examples/division.arp
python scripts/api.py usage --script examples/invalid.arp
```

1. reflection 只说明目录里有元数据。检查 `query arp_scene Scene.create_object_ref --host mixed` 的 availability 是否为 registered-callable；fields 类型的反射记录不能替代脚本绑定。
2. usage 返回 arp.mixed-usage/1。默认 logic.arp 的 registeredModules 和 imports 都有 arp_scene，sceneReferences 只列两处：第 4 行创建对象和第 5 行设置激活状态。每条附函数 ID、行列、公开参数和返回类型。将脚本复制到项目并删除 set_active 那一行，再查应只剩一处引用。它们来自编译指令而非源码文本匹配；不会把反射表所有符号都列进来。
3. division.arp 的宿主也注册了 arp_scene，但 imports 和 sceneReferences 都为空。查询不会调用 create，因此不会触发该入口的除零异常。invalid.arp 则在编译阶段返回 ARP-API-PROJECT-BUILD，按 detail 中的行列修正名称。

只有发行程序时，可用 `& "$game/release/MyGame.exe" --describe | python scripts/api.py usage --report -`。也可以把 UTF-8 JSON 路径传给 --report。仅接受本版 mixed 的报告。版本或注册哈希不一致报 ARP-API-PROJECT-REGISTRATION，绑定或签名不符报 ARP-API-PROJECT-BINDING，报告格式或宿主不匹配报 ARP-API-PROJECT-REPORT。核对 SDK 和 Skill 版本，再从目标程序重新生成。报告是静态引用，不是执行轨迹，未列出不代表动态路径从未使用；只处理可信项目。

若把创建对象移到模块顶层，引用的 function 会指向报告中的 initializer。它是模块初始化代码，不在可查询的项目函数列表里。建议像示例一样在 create 中创建场景对象，以便由宿主决定执行时机。

## mixed 解释器错误

先在本 Skill 目录查询项目脚本。以下检查器仅用于可信脚本：

```powershell
./tools/arp_check_mixed.exe examples/logic.arp --describe
./tools/arp_check_mixed.exe examples/logic.arp --reward 42 2
./tools/arp_check_mixed.exe examples/logic.arp --reward 42 0
```

第一条从编译产物读取 arp.mixed-entries/1，不调用 create。查找 id=arp-fn:logic/reward，确认 resolved=true、parameters 有两个非空 int、result.kind=int。第二条返回 ARP-GAME-REWARD value=21。第三条应报 ARP-GAME-SCRIPT-REWARD，检查 reward 的除数和回溯行号，改回正整数。检查器和项目约定同一组参数；--reward 不会先执行 setup 或 create。

--describe 只列出构建得到的项目函数，不代表都能从宿主安全调用。生成器、捕获外部变量和可变参数需要各自的调用协议。查询引擎导出用 api.py；不要把脚本函数签名当作反射 API。脚本修改后对比项目 MyGame.exe --describe 的 sourceSha256 与本工具回执，若输入文本字节或换行不同先核对构建输入，重新构建并安装。

安装包的 arp_check_mixed.exe 和 mixed 项目从相同的 examples/mixed.cpp 构建，均在主线程创建临时 Scene，使用 ScriptWorldBindings 安装 arp_scene，再由 ScriptSession 构建逻辑模块、调用 create() 并检查返回类型。检查工具读取不超过 1 MiB 的本地开发源并执行；它不是沙盒，也不是发行时读脚本的路径。独立项目在构建时嵌入 logic.arp，修改后必须重建并重新安装。工具输入的模块名固定为 logic，回溯中的 logic.arp 指传入的源文件。

| 诊断 | 复现与修复 |
|---|---|
| ARP-GAME-SCRIPT-SOURCE | 检查文件路径、空字节及字节预算；不得传入项目目录 |
| ARP-GAME-SCRIPT-BINDINGS | 先核对混合宿主的注册流程、生命周期和导入模块 |
| ARP-GAME-SCRIPT-BUILD | [未声明名称](../examples/invalid.arp) 报 missing_score (2:12)，改成 return 42 或显式声明变量后再检查 |
| unexpected token in expression | 如果位置是下一行第 1 列，检查上一行末尾是否缺少赋值右侧表达式。例如把 `self.steps =` 补全为 `self.steps = 26`，再按项目约定重新构建。行列号可能指向解析器读到的下一个符号。 |
| ARP-GAME-SCRIPT-CALL | [除数为零](../examples/division.arp) 的回溯从 reward 第 2 行到 create 第 5 行。用 2 替换实参 0，预期 value=21，正式逻辑应在除法前处理空集合 |
| ARP-GAME-SCRIPT-RESULT | create 必须返回 int。检查签名及每个返回分支，不要把错误值当成默认成绩 |

检查脚本和发布程序的 stdout、stderr、退出码应一致。同版示例 logic.arp 成功时返回 value=42 objects=1。该宿主只绑定 arp_scene，不能用其他宿主的可用模块或 CPU 反射代替。

## 初始化与返回值

在 mixed 项目的 `logic.arp` 使用 [setup.arp](../examples/setup.arp) 的两个入口。重新构建并安装项目，运行 `MyGame.exe --setup`。该选项只适用于此模板。预期 `value=42 objects=1`；将 `create` 的返回值改成 43 后重建，预期 `value=43 objects=1`。

项目宿主在主线程完成模块和场景绑定后，使用 `script/runtime/script_session.h` 的 `ScriptSession::Entry`。以 `session.resolve("arp-fn:logic/setup", entry)` 查找真实入口，检查成功后调用 `session.invokeProcedure(entry, {})`；只有返回 true 才继续 `session.call("create", {}, result)`。前者忽略返回值，不忽略异常；后者要验证 result 的类型和值。入口只属于本次构建的会话，脚本重建或切换模块后重新解析。不要把同步初始化用于需要接收 yield 或等待异步返回的操作。

| 输入 | 诊断及处理 |
|---|---|
| `setup.arp` 未带 `--setup` | `ARP-EXAMPLE-SETUP-REQUIRED`，启用初始化，不能把默认状态当作成功。 |
| `logic.arp --setup` | `ARP-GAME-SCRIPT-ENTRY`，模块未定义 setup。添加无参数入口或使用不需要初始化的原调用。 |
| `division.arp --setup` | `ARP-GAME-SCRIPT-SETUP`，调用栈为 reward 第 2 行、setup 第 8 行。修复 setup 和 create 两处的零除数后再运行。 |

Windows MinGW，链接 ARP::Game。接口均为 C++；反射目录不代表下列类型能被脚本直接构造。完整调用与检查见 [gameplay.cpp](../examples/gameplay.cpp)。

## 生命周期

1. 在场景所属线程通过 scene/scene.h 创建 Scene，createObject 后 reparent 到 rootId 或父对象，检查结果。用 addComponent<T> 挂载派生自 scene/component.h 的 Component。对象和组件归场景所有，跨帧保存 ID 并重新查询，跨场景不可复用 ID。
2. SceneUpdateOptions 指定对象和组件上限。根节点及每个对象各自有一个 Transform。组件预算不够时 update 的 diagnostic().message 为 ARP-SCENE-COMPONENT-BUDGET；先修正预算，不要假定已执行部分回调。
3. 调度边界先处理启停，再首次 onStart，然后 onUpdate 和 onLateUpdate。fixedUpdate 走 onFixedUpdate 而非普通更新和晚更新；不要把同一个时间增量重复送给计时器。运行中新增的组件下次调度才参与。重新启用不重复启动。
4. 在 onDestroy 撤销时间服务和其他外部订阅。外部服务必须比场景活得久。调用 destroyObject 后不再访问原指针；回调内销毁会延迟到调度边界。Passive 场景不能作为玩法运行场景。

## 通信与状态

先 configureEventCapacity，再 queueEvent({目标对象 ID, 事件名, 载荷})。目标不存在、待销毁、名称为空或队列满会返回 false。dispatchEvents 在目标已启动且活跃的组件上调用 onEvent；本次回调新增的消息留到下次派发。不能从回调重入 dispatchEvents。检查派发结果和业务接收结果，队列接纳并不保证接收者活跃。

scene/scene_state_machine.h 的 SceneStateMachine<枚举类型, 规则数> 由组件持有。每条规则为起始状态、事件名、目标状态。构造后检查 configurationError()；空名、重复起点与事件、初始状态不在表中分别报 ARP-STATE-EMPTY-EVENT、ARP-STATE-DUPLICATE-TRANSITION、ARP-STATE-UNKNOWN-INITIAL。过滤无关事件后调用 apply(event)，返回空指针才表示已转换。非法边返回 ARP-STATE-TRANSITION-REJECTED，state() 不变。转换成功后再执行业务动作；外部副作用没有自动回滚。

## 时间与存档

core/time/timer_service.h 的 TimerService 用 GenerationPool<GameObjectId> 分配 owner。schedule 的参数是 owner、TimeDomain、正秒数、是否重复、项目事件编号。主循环每步调用一次 advance(gameSeconds, uiSeconds)，暂停时 Game 增量为 0，Ui 使用未缩放增量。events() 只借用到下次成功推进；先验证 owner 代际再投递。CORE-TIMER-EVENT-CAPACITY 表示整批未推进，保留时间债务，分步重试，不要重放旧事件。销毁时先 cancelOwner 再 erase。

core/io/versioned_yaml_store.h 的 VersionedYamlStore<RoundScore> 复用 AtomicFileService。存档是用户运行数据，不是游戏资产；模型、声音等仍由 Resource 加载。示例最多一个在途请求、4096 字节，YAML 单文档、type=RoundScore、contractVersion=1、destination=Results、points 为 1 到 9999 的整数，拒绝额外字段。保存前同时验证新旧文档；损坏或不兼容时保留原件，另选槽位或做显式版本迁移。

续局用 `store.saveIfUnchanged(path, yaml, std::move(snapshot.bytes))`。snapshot 来自同一路径成功的 load 和 take，保留原始字节直至提交。工作线程先比对文件、校验原文与新文，再执行原子替换。若原件已消失（ARP-FILE-PRECONDITION-MISSING）、已更改（ARP-FILE-PRECONDITION-CHANGED）或不可读（ARP-FILE-PRECONDITION-UNREADABLE），先重新获取最新状态并核实奖励是否已发放，禁止直接退回无条件 save。结构不兼容或损坏时恢复备份或显式迁移。检查之后仍可能有外部写入；这不是文件锁或跨进程事务。

save/load 返回请求句柄。服务与请求上下文要保持存活，在所属线程后续帧 take；成功保存必须同时满足 success 和 committed。超时不证明写入未发生，核对目标后再决定重试。恢复时先校验结果再创建目标场景、挂组件、首次 update。单槽示例不提供多写者冲突仲裁、全世界快照或断电持久性保证。
