---
name: arp-project-scene
description: Create, edit and reopen ARP projects with Editor CLI or MCP. Author 2D tile rooms and check wall, spawn and passage collisions against the engine physics world.
---

# ARP 项目与场景

项目宿主加载已制作的场景文件见 [原生 SDK](../arp-native-sdk/SKILL.md) 的 levels 示例。通过 SceneAssetResource 载入，恢复到独立候选场景并校验后再切换。

在已打开的 Editor 会话中运行 `arp_editor_cli --help`，或查询 MCP `tools/list`。项目模板需要显式项目 UUID、入口场景 UUID 和空的资产包清单。输出目录必须尚不存在。

1. 用 `project.create` 选择 `2d` 或 `3d`。用 `state` 检查项目及入口。
2. 用 `scene.hierarchy.get` 找对象，用 `scene.component.catalog.get` 找支持的组件。对象字段和组件 ID 从 Inspector 查询。
3. 完成修改后用 `scene.save` 保存制作态文档。查询 `scene.task.get` 至完成。重新加载并查询场景以验证结果。

运行[可执行示例](examples/project-roundtrip.md)，从 2D 模板创建项目，查询相机，验证保存重载及失败诊断。

制作 2D 关卡时先用[瓦片地图与碰撞检查](examples/tile-room/README.md)验证地板、墙和出生点。要把地图装进自己的 C++ 宿主，见[原生 SDK](../arp-native-sdk/SKILL.md) 的 tilemap 模板；样例的五个资源文件可整体替换到生成项目。用[发布 Skill](../arp-run-debug-publish/SKILL.md)的 tile-room 配方复现示例宿主回归。运行时物理脚本接口见[玩法 Skill](../arp-gameplay/SKILL.md)。
