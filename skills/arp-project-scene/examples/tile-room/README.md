# 2D 瓦片关卡与静态碰撞

从已安装的 arp-project-scene 目录执行。例子中的地板和墙分别使用图集的 left、right 切片。工具在内存中通过 ResourceManager 依次加载图集、精灵、TileSetResource 和 TileMapResource。TileMapRuntime 对检查区域加载区块，PhysicsWorld2D 对每个圆形探针执行 overlap。

```powershell
& ./tools/arp_level_check.exe ./examples/tile-room
```

预期退出 0，输出 `{"chunks":1,"cells":2,"colliders":1,"probes":2}`。这是 CPU 资源与碰撞验证，不启动窗口，不修改项目，不验收关卡画面或移动物体的连续碰撞。

## 制作与改动

1. 将示例整个目录作为项目输入副本，保留 `atlas.png` 和 `atlas.yaml`。在 [room.yaml](room.yaml) 登记图集、Sprite、瓦片集和地图 UUID。替换贴图要同步真实尺寸、切片名和矩形。此处版本 1 使用静态 Sprite。
2. 在 [tileset.yaml](tileset.yaml) 按 tile ID 定义外观和碰撞。地板 1 不阻挡，墙 2 是 box。半宽、半高和中心偏移按世界单位填写，碰撞类别与掩码按玩法分组声明。不同外观不自动代表不同碰撞。
3. 在 [map.yaml](map.yaml) 选择区块和层，用局部整数坐标填入瓦片。每个轴的格心为 `origin + (chunkIndex * chunkTiles + cellIndex + 0.5) * tileWorldSize`。同一层不能重复占用同一格，quarterTurns 取 0 至 3。示例格心为 (0.5, 0.5)、(1.5, 0.5)。
4. 用 room 的 view 指定检查范围，probes 为世界坐标和正半径，圆必须完整落在 view 内。出生点、通道期望 hits 为 0，墙内为 1。按角色实际碰撞半径填写，命中数是碰撞体数量。每个输入目录最多 16 个驻留区块、256 个可见格、256 个探针、256 个 Sprite。每份元数据限 128 KiB，图集限 16 MiB。

## 故障与修复

- 只在副本里把 map 的第二格从 `tileId: 2` 改为 `tileId: 1`。检查应退出 1 并报告 `ARP-ROOM-HITS probe=1 expected=1 actual=0`。若确实要开门，将第二个探针改为 `hits: 0`，重新检查应成功且 colliders 为 0；若要保留墙，恢复 tileId。
- 不存在的 tileId 返回 `ARP-2D-TILEMAP-CELL`；错误 Sprite 绑定返回 `ARP-2D-TILESET-VISUAL`；探针半径非法或越界返回 `ARP-ROOM-PROBE-BOUNDS`。不要通过放大检查容差掩盖资产错误。

实际游戏需由宿主登记地图、更新区块驻留、步进物理世界和提交绘制。工具也能预检版本 2 的地图目录：新增非空 animations，逐条声明 resourceId、loop: true 和 frames。各帧填写 spriteId、seconds、eventId。animated: true 的瓦片 visualId 必须指向动画。不能把 Copperlight 的 content.yaml 直接改名替代 room.yaml。独立工程见[原生 SDK](../../../arp-native-sdk/SKILL.md) 的“从 Copperlight 提取动画地图”。双房间示例仍只接受版本 1。
