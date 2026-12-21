# 2D 瓦片关卡与角色移动

在已安装的 arp-run-debug-publish 目录执行。将 ArpRoot 设为安装根，Workspace 设为已有的可写工作目录。项目和发布目录必须是新路径。需要 Python 3.11+、Windows 和 Vulkan。无需启动 Editor。

```powershell
$room = Join-Path $Workspace 'Room Project'
$release = Join-Path $Workspace 'Wall'
Copy-Item ./examples/tile-room $room -Recurse
python ./scripts/run_scripted_example.py $ArpRoot --room $room --output $release
& "$release/Play.cmd"
```

方向键每次移动一格，Esc 退出。发布前会在隐藏窗口运行固定输入；发布后整个目录可搬迁。只测制作副本时用 `--smoke` 代替 `--output $release`。复验独立目录用 `& "$release/arp_player.exe" --smoke-window "$release/boot.arp.yaml"`。

## 改关卡

- [room.yaml](room.yaml) 声明 Sprite、TileSet、TileMap 身份、物理探针和区域。与离线检查器使用同一加载路径。源图 [atlas.png](atlas.png) 的切片和 pivot 见 [atlas.yaml](atlas.yaml)。游戏资产从 ResourceManager 加载，瓦片与角色由同一 RenderGraph 精灵 pass 提交。
- [tileset.yaml](tileset.yaml) 定义地板 1、墙 2、通风格 3、指示灯 5。只有 solid 墙产生碰撞。编辑 [map.yaml](map.yaml) 时按左下角原点计数，瓦片排序层低于角色。该宿主显示固定 768×576、96 像素每单位的区域，以 view 中心为相机中心。使用静态瓦片，不支持动态刚体交互或自动寻路。
- [walk.arp](walk.arp) 在 (1.5, 2.5) 创建角色外观，通过 world_transform 和 composeTransforms 做相对移动。宿主检查出生点并对每段位移执行圆形扫掠，命中墙或越过 view 边界就恢复前一位置。不需要在脚本里复制地图碰撞算法。
- [play.json](play.json) 指定角色半径和 1 至 120 步测试输入，每帧一步，支持 left、right、up、down。初始两次 right 预期 `PLAYER-ROOM x=2.5 y=2.5 blocked=1 cells=48 sprites=49`。

只将制作副本 map.yaml 中 `x: 3, y: 2, tileId: 2` 改成 `x: 3, y: 2, tileId: 1`。测试应报 `PLAYER-ROOM-EXPECTATION`。确认需要开路后，将 play.json 的 expectX 改为 3.5，expectBlocked 改为 0。改用新的输出目录 Passage 再发布，保持输入不变。修改已发布的地图字节会触发 `ARP-ROOM-FINGERPRINT`，应从制作目录重新发布。

## 双房间与传送门

对未经修改的项目副本使用以下命令。发布器需要 PyYAML 读取 Editor 场景，发布目录运行不需要 Python。此模式使用 [portal.json](portal.json)，不读 play.json。

```powershell
python -m pip install PyYAML
$release = Join-Path $Workspace 'PortalDefault'
python ./scripts/run_scripted_example.py $ArpRoot --room $room --portal --output $release
& "$release/Play.cmd"
```

按下方向键向下进入箭头格，再向右移动。宿主预加载 map.yaml 和 [next.yaml](next.yaml)，共用图集与瓦片集，各自保留物理世界。脚本请求位移，宿主对墙体扫掠并以 60 Hz 固定步推进动态圆形刚体。wallMask 2 只检测示例墙，传感器与角色使用类别 1。仅匹配玩家与入口的 SensorBegin 事件切换一次，第二房间没有返回门。自动验收应输出一次 `event=SensorBegin arrival=5.5,2.5`，最终 `x=6.5 y=2.5 blocked=0`。

### 从 Editor 修改落点

用开发包 Editor 启动指向 Workspace 的远程会话，配置本终端的 URL 和 token。此例只保存两个根标记的位置，不支持直接在 Editor 中刷瓦片。磁盘上的 [markers.arp.yaml](markers.arp.yaml) 是发布输入，Portal 是源房间传感器中心，Arrival 是第二房间落点。移动入口时也要在 map.yaml 同步移动指示灯。

```powershell
$cli = "$ArpRoot/bin/arp_editor_cli.exe"
& $cli project.open $room
& $cli activate workspace_3D
& $cli scene.load markers.arp.yaml
# 每次 load/save 若返回 pending，使用 scene.task.get <taskId> 等到 succeeded 后再继续。
$objects = (& $cli scene.hierarchy.get | ConvertFrom-Json).sceneHierarchy.entries
$landing = $objects | Where-Object name -eq 'Arrival'
& $cli scene.select $landing.objectId
& $cli scene.selection.transform move world active 0 -1
& $cli scene.save markers.arp.yaml overwrite
& $cli project.close
& $cli project.open $room
& $cli scene.load markers.arp.yaml
& $cli scene.inspector.get $landing.objectId
```

将项目副本 portal.json 中的 expectX 改为 5.5，保持 steps 不变，再向新目录 Portal 发布。预期 arrival=4.5,2.5，最终 x=5.5。原始配方用下方回放脚本的 PortalDefault，编辑后用 Portal。

| 负向输入 | 预期 |
|---|---|
| steps 改为只有 right | PLAYER-ROOM-PORTAL-NOT-ENTERED |
| Arrival 放到墙里 | PLAYER-ROOM-SPAWN |
| Portal 放到墙里 | PLAYER-ROOM-PORTAL-BLOCKED |
| 篡改发布后的 next.yaml | ARP-ROOM-FINGERPRINT |

## 检查点与继续游戏

仅 `--portal` 发布的双房间示例支持检查点。首次运行 `Continue.cmd`，按下方向键进入第二房间，向右走一步，按 Esc 退出。再次运行 `Continue.cmd`，角色回到第二房间的 Arrival，而非退出位置。过门前退出不会创建记录。`Play.cmd` 始终从第一房间开始，既不读取也不覆盖已有进度。

每次成功移动计一步，撞墙不计。进入第二房间时保留步数并通过 FileService 异步写入一次。默认存档为 `%LOCALAPPDATA%\ARP\TileRoom\<boot 文件的 SHA-256 十六进制摘要>\arrival.yaml`。游戏资产仍从 Resource 加载；存档只记录检查点身份和步数，坐标来自发布包的 Arrival 标记。该示例不保存任意场景、脚本变量或最后位置。

运行 `python ./scripts/run_scripted_example.py $ArpRoot --room $room --portal --smoke` 或发布双房间版本时，脚本自动在临时目录用两个独立进程验证存档与恢复。默认配方应退出 0 并输出一行 `{"checkpoint": "Arrival", "moves": 1, "resumed": true}`。测试存档不会打入发布目录或写进用户默认槽。遇到 `ARP-ROOM-CHECKPOINT-MISSING`、`-COMMIT` 或 `-RESTORE` 时分别检查入口事件、写入回执或重启日志。

要在已发布或搬迁后的游戏中独立复验，指定一个全新的绝对目录：

```powershell
$slot = Join-Path $Workspace 'User Checkpoint'
if (Test-Path $slot) { throw 'Choose an unused save directory' }
1..2 | ForEach-Object {
    & "$release/arp_player.exe" --smoke-window "$release/boot.arp.yaml" --save-dir $slot
    if ($LASTEXITCODE) { throw "Checkpoint run $_ failed" }
}
```

1. 首次：一次 `event=SensorBegin`，`PLAYER-SAVE-COMMITTED checkpoint=Arrival moves=1`，走完固定输入后 `PLAYER-ROOM-PROGRESS moves=2`。
2. 重启：`PLAYER-SAVE-RESUMED checkpoint=Arrival moves=1 x=5.5 y=2.5`。编辑过落点则 x=4.5。恢复烟测不再注入移动，不应出现 SensorBegin，存档字节不变。交互运行可用 `--run-window` 代替 `--smoke-window`。

只在测试副本上复现故障：将 arrival.yaml 的 moves 从 1 改成 2，保留原校验和，重启应报 `PLAYER-SAVE-CORRUPT`。不支持的版本或检查点报 `PLAYER-SAVE-CONTRACT`；指定同一存档目录但更换 boot 文件内容，报 `PLAYER-SAVE-RELEASE-MISMATCH`。v1 按规范化字节和 boot 指纹校验，不能用作防作弊。失败时保留原文件，恢复匹配的备份或改用新目录，不自动覆盖坏档。

## 用 ArpScript 制作任务

在本 Skill 目录运行，使用未改动的双房间项目副本。[quest.arp](quest.arp) 定义玩法，[quest.json](quest.json) 定义初值和验收预期，[quest-hud.json](quest-hud.json) 指定显示字段。先测试，再把 `--smoke` 替换成 `--output $release` 发布。

```powershell
$release = Join-Path $Workspace 'Quest'
python ./scripts/run_scripted_example.py $ArpRoot --room $room --portal --source "$room/quest.arp" --state "$room/quest.json" --hud "$room/quest-hud.json" --smoke
if ($LASTEXITCODE) { throw 'Quest failed' }
```

| 时刻 | 脚本规则 | coins | has_key | stage |
|---|---|---|---|---|
| initial | 制作时写入 DemoBehaviour 的字段 | 10 | false | 0 |
| expectArrival | 进入第二房间收到一次 `room.arrived`，payload 为 `Arrival`；发放钥匙和金币后保存 | 15 | true | 1 |
| expectFinish | 成功进入第二房间的箭头格，收到 `room.objective`，payload 为 `Exit`，消耗钥匙 | 15 | false | 2 |
| 重启 Continue.cmd | 在 on_start 前恢复字段，不再次发放奖励 | 15 | true | 1 |

验收以退出码 0、`PLAYER-ROOM-STATE` 日志和 JSON 报告的 `"scriptFields": {"coins": 15, "has_key": true, "stage": 1}` 为准。交互运行不强制按预期路线走。不要在 on_start 中重置持久字段，角色变换仍由地图落点控制。

**增加奖励**：给 DemoBehaviour 增加 `bonus: int`，在发放钥匙的分支增加 `self.bonus += 5`。在 quest.json 的 initial、expectArrival、expectFinish 中分别加入 bonus 值 10、15、15。在 quest-hud.json 数组末尾增加 `{"field":"bonus","label":"BONUS","max":99}`。重跑应报告 bonus 为 15。更换脚本或重新发布后使用对应版本的存档。

三个配置对象必须与 DemoBehaviour 的全部自定义字段同名同类型。使用 ASCII 标识符，支持 bool 和有符号 32 位 int，不支持引用或容器。v2 记录带 scriptFields，整个存档不超过 4096 字节，仍只保存首次过门。未传 `--state` 时沿用 v1。不要把资产或图形资源放进存档。

- 将 expectFinish.stage 改为 3，发布应以 `PLAYER-ROOM-STATE-FINISH` 失败，不生成发行目录。恢复为 2 后重试。
- 三组字段不同或类型不符：`ARP-ROOM-STATE-KEYS` / `ARP-ROOM-STATE-TYPE`。初值与脚本声明不匹配：`ARP-ROOM-STATE-INITIAL`。
- 过门或重启后实际字段与预期不符：`PLAYER-ROOM-STATE-ARRIVAL` / `PLAYER-ROOM-STATE-RESUME`。先查脚本对字段的赋值顺序，再核对预期。

### 用地图触发任务

[portal.json](portal.json) 中 `portal.objective` 可选，指定 id、spriteId 和正数 sensorRadius。这里用 Exit、lamp 对应的 Sprite UUID 和 0.35。只在第二房间已加载的瓦片中查找该 Sprite，使用其 pivot 作为圆形传感器中心。使用唯一的静态标记；不要用重复的地板或动画帧作为目标。第一房间的同图标传送门不计入目标。

脚本只在 `player.key` 中请求位移。碰撞检查后实际移动并产生玩家与目标的 SensorBegin，才派发 `room.objective`。离开后再进入可以再次收到事件；quest.arp 以 stage 和 has_key 防止重复消费。默认任务应打印一次 `PLAYER-ROOM-OBJECTIVE event=SensorBegin id=Exit x=6.5 y=2.5`，JSON 报告中 `objectiveEntries` 为 1。该计数是首次烟测进入次数，不代表消费次数。重启只恢复到过门检查点。

**绕路验收**：保持默认 Arrival，在项目副本 portal.json 中将 steps 改为 `["down","down","right","right","up"]`、expectBlocked 改为 1，其他字段不变。重新运行上面的任务命令。在 (6.5,1.5) 向右撞墙后应仍有钥匙；最后向上进入 (6.5,2.5) 才进入阶段 2。开启 HUD 后，第 3、4 帧都应打印 has_key=1 和 stage=1，第 5 帧为 has_key=0 和 stage=2。

**移动目标**：从默认项目开始，将 next.yaml 中 (6,2) 的 tileId 从 5 改成 1，将 (6,3) 从 1 改成 5。保持原输入会报 `PLAYER-ROOM-STATE-FINISH`。给 steps 末尾追加 up，改 expectY 为 3.5 后重测。若已用 Editor 将 Arrival 改为 (4.5,2.5)，还要多走一步 right 才能到第 6 列，目标 expectX 仍为 6.5。

| 诊断 | 修复 |
|---|---|
| ARP-ROOM-OBJECTIVE-MISSING / ARP-ROOM-OBJECTIVE-AMBIGUOUS | 核对 room.yaml 的 Sprite UUID、tileset.yaml 的 visualId 和 next.yaml 的标记数量，确保只有一个匹配项 |
| ARP-ROOM-OBJECTIVE-BOUNDS / PLAYER-ROOM-OBJECTIVE-BLOCKED | 检查目标圆形范围是否超出 view 或与墙体相交 |
| PLAYER-ROOM-OBJECTIVE-AT-SPAWN | 将目标和 Arrival 分开，两个圆不能接触或重叠 |

### 动态 HUD

按数组顺序显示 1 至 4 列，每列用 field 绑定一个不同的脚本字段。label 使用 1 至 16 个可打印 ASCII 字符，实际宽度不能超出列。布尔值不填 max，显示 YES 或 NO；整数必须填写 max，显示范围为 0 到 max，最大 99。脚本可以保存更大值，但不能绑定至本 HUD。省略 `--hud` 可仅运行任务。

发布自动打包本 Skill 的 [位图字体](../pickup2d/hud/font.yaml)、图集和授权说明。通过 Resource 加载 UiBitmapFontResource，用 BitmapTextResolver 预排字形，和房间共用 RenderGraph 精灵通路。不需要自己实现字体 atlas。带 HUD 时视口为 768×640，地图上方预留 64 像素。

- 将 coins 的 max 改为 14：预期 `ARP-ROOM-HUD-RANGE`。改为不存在的 field：`ARP-ROOM-HUD-BINDING`。给布尔字段填写 max：`ARP-ROOM-HUD-TYPE`。
- 文字过宽：`PLAYER-ROOM-HUD-BOUNDS`。运行过程中值超界：`PLAYER-ROOM-HUD-RANGE`，不会截断。篡改发布目录的 media/font.png：`PLAYER-WINDOW2D-FONT-FINGERPRINT`。
- 查看 `PLAYER-ROOM-HUD frame=1 coins=15` 等逐帧日志。布尔值在日志中为 0 或 1。首次运行依次显示上表前三行，已有检查点时所有帧都显示第四行。

## 回放

原始地图用 Wall，开路版用 Passage。下例使用 PATH 中的 RenderDoc 和全新的捕获路径。更换输出目录时同步修改 release。

```powershell
$env:ARP_ROOM_CASE = 'Wall'
$env:ARP_RENDERDOC_TOOLS = Join-Path $PWD 'tools'
$env:ARP_RENDERDOC_CAPTURE_PATH = "$release/room"
renderdoccmd capture -w --opt-api-validation "$release/arp_player.exe" --smoke-window "$release/boot.arp.yaml"
$env:ARP_RENDERDOC_ANALYZE_CAPTURE = "$release/room_capture.rdc"
qrenderdoc --python "$env:ARP_RENDERDOC_TOOLS/analyze_pickup_renderdoc.py" | Out-Null
if ($LASTEXITCODE) { throw 'Room replay failed' }
Get-Content "$env:ARP_RENDERDOC_ANALYZE_CAPTURE.json"
Remove-Item Env:ARP_RENDERDOC_CAPTURE_PATH,Env:ARP_ROOM_CASE
```

回放工具针对原配方布局检查 49 个实例、角色坐标与目标格的 UV。Wall 的 actorX 为 2.5，tileSlice 为 1；Passage 分别为 3.5 和 0。截图在相邻的 .rdc.png。

回放检查点时，使用新的捕获路径，给捕获命令末尾增加 `--save-dir $slot` 并指向已提交的存档。将 ARP_ROOM_CASE 设为 ResumeDefault（默认落点）或 Resume（编辑后）。两者的 tileSlice 都应为 2，actorX 分别为 5.5 和 4.5。

带 HUD 的默认任务配方使用下表参数。把上方命令的 `$env:ARP_ROOM_CASE` 改为目标名称，在捕获前设置 `$env:ARP_ROOM_CAPTURE_FRAME` 为对应帧号。每次使用新捕获路径。分析器核对地图批次和第二批次字形 UV，输出 JSON 中的 hud 字段按绘制顺序拼接各列。自定义字段或改动落点后不能直接使用默认断言。

| ARP_ROOM_CASE | ARP_ROOM_CAPTURE_FRAME | 存档参数 |
|---|---|---|
| Initial | 0 | 无 |
| Arrival | 1 | 无 |
| Finish | 2 | `--save-dir $slot`，指定新目录 |
| Restored | 0 | 使用 Finish 已写入的同一个目录 |

结束后执行 `Remove-Item Env:ARP_ROOM_CAPTURE_FRAME`。过门和恢复的第二批次都应解出 COINS 15、KEY YES、STAGE 1。

使用绕路验收输入时，Approach、Blocked、Finish 分别捕获第 3、4、5 帧，前两次不指定存档。分析器还会核对目标瓦片和角色所在格；Approach 和 Blocked 的角色均应在目标下方一格。
