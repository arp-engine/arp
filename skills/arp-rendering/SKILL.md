---
name: arp-rendering
description: Build ARP sprite or lit mesh renderers, configure cameras, shadows and FXAA post-processing, compile Slang shaders, implement custom RenderGraph passes and analyze RenderDoc captures.
---

# ARP 渲染与相机

同一模型在另一视图里变暗时，先用[方向光的视图筛选](examples/lit3d.md)比较 --light-view world 和 map，检查 RenderScene 批次版本、灯光图层与 RenderView 掩码。

换了自己的图集或 HUD，用[项目精灵截帧](references/pipeline.md#项目精灵截帧)的 `project` 模式。读取实际绑定图集和有序切片，再按项目预期检查画面。保留原示例模式验证未修改的模板。

要在受光或阴影之后做屏幕空间抗锯齿，请用 [FXAA 后处理](examples/post.md)。它演示如何在同一张图里连接场景颜色、全屏采样与呈现，并用 RenderDoc 检查处理前后的像素。

静态 GLB、透视相机、线性贴图、Lambert 材质、环境光和逐帧方向光从[独立受光网格](examples/lit3d.md)开始。输入是带法线和 UV 的几何、贴图元数据与 PNG、basic_forward 工件；输出为 RenderGraph 帧、JSON 和可选捕获。对应原生项目模板 lit3d。

嵌入五贴图的静态金属粗糙度 GLB、线性 HDR 和显示转换见 [arp-3d](../arp-3d/SKILL.md)，独立宿主选 [arp-native-sdk](../arp-native-sdk/SKILL.md) 的 pbr3d。不要将 lit3d 的几何输入契约套到 PBR 材质上。

需要静态不透明网格投影和接收方向光阴影时，按[双 Pass 阴影](examples/shadows.md)制作 GLB、配置 D32 图和比对最终图像。该路径不支持透明投影、级联、蒙皮、PBR 或点光源。

制作项目 Shader 时按[离线 Slang 示例](examples/shader.md)生成 SPIR-V、MSL、WGSL、反射与发布清单，校验后整体部署。不要在游戏帧内编译。

项目级 C++ 的 2D 相机、图集、RenderGraph、自定义清屏 Pass 和 Vulkan 捕获从 [独立图形宿主](examples/sprite2d.md) 开始。输入是已登记的图集、相机位置、同版 Shader 套件和窗口参数，输出是三帧呈现结果或可回放捕获。需要构建时选择 [原生 SDK](../arp-native-sdk/SKILL.md) 的 sprite2d 模板。无需 Editor 和示例 Player。

用 `2d` 或 `3d` 模板取得明确的相机和场景配置。通过 Editor 的对象 Inspector 核实相机类型及字段。遇到可选能力先查实际能力，再选择已支持的渲染路径。使用 Slang 编译着色器时保持反射和目标工件来自同一版本。

运行[能力查询示例](examples/capabilities.md)。按[管线参考](references/pipeline.md)检查输出路径、输入资源及目标平台捕获。
