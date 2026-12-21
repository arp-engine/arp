# 从植被 GLB 和高度图发布地形

在已安装的 `arp-assets` 目录运行 `python scripts/check_terrain_catalog.py`。脚本从临时工作目录调用包内工具，检查损坏的 GLB 被拒绝，再生成并重定位地形包。重新查询时，脚本已删除整个临时源目录。成功结果包括 `vertexCount=3`、`indexCount=3`、`height=4` 和 `hasVegetation=true`。如需保留产物，传入 `--output <尚不存在的目录>`。

## 用自己的源文件

把 [catalog.yaml](catalog.yaml)、[terrain.yaml](terrain.yaml) 和它们引用的源文件复制到项目的制作目录。以下命令从制作目录执行，`$tool` 指向安装包中的 `skills/arp-assets/tools/arp_terrain_asset_tool.exe`。目标的父目录须已存在，目标包路径须可新建。

```powershell
& $tool cook-catalog catalog.yaml catalog.arpkg
& $tool build terrain.yaml terrain.arpkg
& $tool inspect-catalog terrain.arpkg 3ea4c197-d012-4e64-8f5f-6a415ec2c109 grass-a
& $tool sample terrain.arpkg 3f6fbcca-17d2-46a6-9817-2af357399301 1 1
```

在 `catalog.yaml` 中为每个 GLB 声明米制比例、颜色、风参数和材质槽对应的 `MaterialResource` UUID。样例使用 [plant.glb](plant.glb) 中的一个三角形，以及由 ARP 原生封装器写出的无纹理 [材质包](materials/manifest.arpkg.yaml)。自己的项目可在 `dependencyPackage` 指定已有的封闭材质包。复用既有资源时保留 UUID，新增逻辑资源时分配新 UUID。

`static-glb-geometry/v1` 接收一个无变换的网格节点，内嵌单一缓冲，图元为带索引的三角形。每个图元显式提供材质槽、`POSITION`、`NORMAL`、`TEXCOORD_0` 和 `TANGENT`。材质槽的 GLB 对象只允许可选名称，实际材质从 YAML 的 UUID 绑定取得。节点变换、贴图、蒙皮、动画和扩展会触发拒绝。请让导出器生成这一明确子集。

在 `terrain.yaml` 中声明地形范围和高度格点。样例高度图是两行两列，行内 X 递增，行间 Z 递增，原始高度依次为 `1, 3, 5, 7`。[heights.f32le](heights.f32le)

高度图为紧密排列的小端 float32，无文件头。宽、高各为 `对应轴 tileCount × (samplesPerEdge − 1) + 1`。`scale` 和 `offset` 将源数值换算为世界高度。`catalogResourceId` 指定已制作的目录，`prototypeId` 对应目录中的 `templateId`。

最终 `terrain.arpkg` 包含加载所需的目录、材质和地形数据，可独立搬移。要登记到现有 3D 项目，把包放到项目内的 `assets/terrain.arpkg`，在 `project.arp.yaml` 的 `assetPackages` 列表追加 `assets/terrain.arpkg`，再通过 Editor CLI 重新打开项目。项目登记后可继续使用 `inspect-catalog` 和 `sample` 检查包里的数据。

## 检查失败

命令返回 `0` 表示成功，其他退出码的诊断来自 stderr。`inspect-catalog` 按 `assetId` 查找模板，错误名称返回 `ARP-VEGETATION-TEMPLATE-NOT-FOUND`。`sample` 接收十进制世界坐标 X、Z。传入 `(3, 1)` 会得到 `ARP-TERRAIN-SAMPLE-OUT-OF-BOUNDS`。若 GLB 被截断或违反几何契约，`cook-catalog` 将返回导入诊断并拒绝发布目标包。

本样例验证资产制作和运行时 CPU 读回。关卡中的显示、碰撞与独立 3D Player 需要各自的场景与平台验收。
