# 用五步回放学会写一条规则

在 Windows 安装包的 arp-gameplay 目录，打开 [rules.arp](../examples/rules.arp)，运行：

```powershell
./tools/arp_check_mixed.exe examples/rules.arp
```

退出 0，输出 `ARP-GAME-READY mixed value=8 objects=0`。工具会编译并执行脚本，只传入可信文件。这里的 0 指没有创建场景对象，脚本里仍有一个 Round 实例。不需要项目、窗口或 Player。

## 先跑通一次状态更新

按 `create → reset → step` 阅读。目标顺序是 2、1、3、0、2，实际第三步按错。每次命中得 1 分；每连续命中两次，额外加 pair_bonus 分并重新计数；失误清空连击。命中与否都消耗一步。

| 输入 | 2 | 1 | 0 | 0 | 2 |
|---|---:|---:|---:|---:|---:|
| 下一步下标 cursor | 1 | 2 | 3 | 4 | 5 |
| 本步后连击 streak | 1 | 0 | 0 | 1 | 0 |
| 累计 score | 1 | 4 | 4 | 5 | 8 |

第二步后下标是 2，得分已经是 4。不能用分数索引目标。用 `cursor == len(pattern)` 判断完成，用 `step` 的布尔返回值触发单次反馈，分数只用于结算、显示和存档。

| 写法 | 这里的含义 |
|---|---|
| `var pair_bonus: int = 2` | 模块变量。函数内也用 var 声明局部变量；类字段直接写 `score: int`。 |
| `var actions: [int] = [2, 1, 0, 0, 2]` | 整数数组。用 `len(actions)` 取长度；`range(0, len(actions))` 不包含终点。先判界再下标访问。 |
| `def step(self, action: int) -> bool:` | 缩进划分方法体。用 `self.cursor` 修改实例，调用时只传 `game.step(actions[i])`。显式调用 reset 初始化和重开。 |
| `if hit:`、`else:`、`return hit` | 比较用 `==` 或 `!=`；布尔字面量是 `true` 和 `false`。注释从 `#` 开始。 |
| `raise "ARP-RULES-FINISHED"` | 把不合法调用变成能查到脚本栈的失败。前缀 ARP-RULES 是项目规则，不是引擎错误码。 |

## 改一处，复跑同样的输入

在可写项目目录创建脚本副本。只改下表中的一项，运行同一工具并传副本路径。每行从原版开始，失败项应退出 1，报 `ARP-GAME-SCRIPT-CALL` 和对应原因。

| 变更 | 预期及修复 |
|---|---|
| pair_bonus 从 2 改成 3 | `value=10 objects=0`，还是五步四次命中。 |
| actions 删掉末项 | `ARP-RULES-INCOMPLETE`，补齐最后一步。 |
| actions 末尾再加一个 2 | `ARP-RULES-FINISHED`，完成后停止向本局传入动作。 |
| actions 第三项改成 3 | `ARP-RULES-HITS`，现在是全中；若这是新用例，同步修改对命中数的断言。 |

## 接到自己的宿主

mixed 工具默认调用一次无参 `create() -> int`，加 `--setup` 时先调无参过程 setup；本例没有 setup。文件名在诊断中统一显示为 logic.arp。语法或名称错误看 [BUILD 行列号，执行错误看 CALL 栈](runtime.md)。需要检查实际签名或传入参数时，用同页的 --describe 和 --reward 流程。

在持续运行的宿主中，把回放用的 create 换成项目约定的入口，在开局创建并持有状态，每个有效动作调用一次 step，不要每帧重建状态或重复播放数组。先查宿主注册的模块，再使用场景对象；脚本组件另见[挂载和生命周期](script-component.md)。更改分数范围时，同时检查 C++ 返回值校验、存档版本与上限、HUD 数字容量和回放断言。若改变返回类型或参数，必须同步更改宿主；不要用 mixed 检查器验证另一个宿主的入口。
