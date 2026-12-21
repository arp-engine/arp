---
name: arp-assets
description: Assemble separate PNG frames into a Resource-validated sprite atlas, import existing atlases, cook GLB vegetation and terrain, query cooked data or register ARP asset packages.
---

# ARP 项目资源

有逐帧 PNG 时，用[散图制作](examples/sprite-atlas/README.md#从单帧图片制作图集)显式声明轴心、像素单位和切片名，由工具排版并交给 Resource 导入。已有 PNG 和切片表时直接[导入图集](examples/sprite-atlas/README.md#导入现有图集)。静态 GLB 网格和源身份见 [arp-3d](../arp-3d/SKILL.md)。

制作独立 BaseColor PNG 时用 [arp-resources](../arp-resources/SKILL.md) 的 arp_texture_cook 显式指定 UUID、颜色空间和透明度，不要创建无意义的精灵图集。

TTF/OTF 字体的 Cook、检查和控件绑定由 UI Skill 提供。[2D 字体工作流](../arp-ui/SKILL.md)

游戏资产统一交给 `resource` 管理。制作工具可以读取原始文件。导入时声明源格式、资源 UUID、类型、依赖和预算，经对应领域的导入器和资源写入器生成可登记、可读回的原生资源。游戏运行时按资源身份取用。离线预览成功只验收该工具覆盖的制作环节。[资源管理](../arp-resources/SKILL.md)

制作地形和植被时，使用本包的 `tools/arp_terrain_asset_tool.exe`。`cook-catalog` 将符合 `static-glb-geometry/v1` 的 GLB 转换为植被目录，`build` 将高度图、目录和实例组装为封闭地形包。用 `inspect-catalog` 和 `sample` 读取已打包的资源，获取可供自动检查的 JSON。[地形和植被示例](examples/terrain-catalog/README.md)

已有 ARP 原生包时，在项目清单 `assetPackages` 中按依赖顺序声明项目根目录内的包路径。资源 UUID 从包清单取得。打开项目并检查载入诊断，再从对象 Inspector 核对实际资源字段。[包登记示例](examples/package-registration.md)

带材质贴图的静态 GLB 按 [arp-3d](../arp-3d/SKILL.md) 的 --scene 流程制作、核对材质索引和嵌入图片。带蒙皮和动作的 GLB 用 [arp-animation](../arp-animation/SKILL.md) 的 animated-glb-source/1 明确选场景和采样片段。FBX 需要独立契约。植被步骤接收明确声明的几何子集和 ARP 材质绑定。
