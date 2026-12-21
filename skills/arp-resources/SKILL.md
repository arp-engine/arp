---
name: arp-resources
description: Cook and pack ARP resources, import PNG textures, stream 2D chunks by viewport, verify async loading and release by UUID, or inspect native packages.
---

# ARP 资源管理与加载

需要同时更新场景和材质时，见 [原生 SDK](../arp-native-sdk/SKILL.md) 的 levelpack --update。先在独立管理器校验候选包，提交后释放旧场景及其依赖。

包里有多张贴图时，参考[材质与底色贴图](examples/cooked.md#材质与底色贴图)，通过 material 的 texture/baseColor 绑定选择资源，验证重新绑定和资源释放。

收到 Loose 或 Packed 目录但不知道 UUID 时，先运行 `./tools/arp_cooked_texture.exe --input "$Delivery" --catalog`。按[发行目录检查](examples/cooked.md#查询发行目录)核对类型、版本与依赖，再用真实身份加载。不能从文件名、列表顺序或示例常量推断绑定。

离线查验整包时运行 `./tools/arp_cooked_texture.exe --input "$Delivery" --check-package`。逐项经 ResourceDomain 取得租约、检查依赖就绪、释放并收集，关闭成功后输出 arp.cooked-binding/1。ARP-COOKED-LOAD 后的 UUID 指出加载失败的条目；核对目录与载荷是否来自同次封包。不能把全量同步检查放进游戏帧。

独立 PNG 或已有 ARP 资源包进入发行流程时使用 [Cook、封包与异步加载](examples/cooked.md)。支持显式 UUID、颜色空间和透明度。跨视口 CPU 分块加载用同页 --stream 示例。原生项目接入参考 [资源域示例](examples/cooked.cpp) 与 [arp-native-sdk](../arp-native-sdk/SKILL.md) 的 cooked 模板。

先确定资源 UUID、类型和包依赖。在 `project.arp.yaml` 的 `assetPackages` 中按依赖顺序声明项目根目录下的包，重新打开项目，再通过组件目录、Inspector 和 `scene.resource.locate` 核实引用身份及文件位置。

场景、模型、材质、贴图、字体、图集、音频、动画和特效统一沿用 `resource` 的身份、依赖、版本、预算与诊断契约。Gameplay 和组件通过受管理的类型引用或句柄取用 Ready 资源，资产读取与解码由已声明的资源加载路径负责。进入渲染的资源以当前代际对应的 GPU 资源导入 RenderGraph，再声明每个 pass 的使用方式。[渲染](../arp-rendering/SKILL.md)

遇到加载问题先用包内工具复现。它调用原生包读取器，按 UUID 验证 Ready、卸载和重载代际。此诊断使用自己的 ResourceManager，每次进程退出后释放资源。[资源组往返示例](examples/lifecycle.md)

通过 [arp-assets](../arp-assets/SKILL.md) 制作原生资源。项目里遇到旧资源句柄时，检查代际并按 UUID 重新取得句柄。角色资源的显式热替换、无变更与回滚见 [原生项目](../arp-native-sdk/SKILL.md) 的 skinned 模板。离线增量 Cook 不能替代运行中的依赖热更新。按需读一个封包资源也不表示已完成持续 Streaming。

发布需要锁定运行时输入时，使用已接入封闭来源清单的宿主。`arp.sealed-asset-sources/1` 声明相对路径、字节数和 SHA-256。启动先在预算内校验文件，然后由现有领域加载器按 UUID 和类型完成资源加载。场景继续使用原生 `.arpkg`，音频用 `.arpaudio`，Shader 使用同一发布版本的工件。[Copperlight 制作与打包入口](../arp-run-debug-publish/SKILL.md)
