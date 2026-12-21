# Controller 与骨骼混合

项目 C++ 链接 ARP::Game。入口在 animation/animator_controller.h、animation/blend_tree.h 和 animation/skinned_mesh_player.h，均为 animation 命名空间。按[双片段命令](../examples/rig.md#状态切换与一维混合)验证。此路径针对单个状态内的参数混合，状态之间是零时长切换。

1. 通过 ResourceManager 加载 AnimatedMeshSourceResource，检查句柄 Ready 与 asset()。从同一不可变资产的 clips 按唯一名称取节点指针。不要把另一版同名片段或另一骨架的指针加入树。资源重载时停止旧的求值，在释放旧资产前销毁借用它的树和播放器，用新句柄重建。
2. 先完整构造 AnimatorControllerAsset 的参数、状态和 transitions，再创建 AnimatorControllerRuntime。定义对象被引用，必须比实例长寿且不再修改。示例在 Rest 状态触发 Start，advance(0) 消费触发器并进入 Motion。先检查 currentStateName() 再选树，切换失败不可继续采样旧动作。
3. 让 BlendTree1D.parameter 精确匹配一个 Float 参数。nodes 至少两个，每项为片段指针和有限、严格递增阈值，片段时长须有限且大于零。示例用 0、1。超出区间取端点，区间内只混合相邻两段。setFloat 的返回值仅表示参数匹配，调用方要拒绝非有限输入。
4. 在游戏更新线程上，每个角色保留自己的控制器与 SkinnedMeshPlayer，输入有限非负游戏时间增量。每步仅推进一次 controller.advance(dt)，然后调用 player.updateBlendTree(tree, controller)。返回空指针表示成功，才能读取 modelPose() 或 skinMatrices()。用 normalizedTime() 乘各自片段时长同步相位，未写通道和关节保留各自的绑定姿势。覆盖旋转和可选 IK 在混合后应用。
5. ANIMATION-BLEND-STATE：播放器或当前状态不可用。-PARAMETER：驱动名、类型或值不合法。-RIG：节点不是当前资产内的片段。-TREE：阈值、时长或节点数错误。-SAMPLE：相位或通道采样失败。-FINALIZE：模型姿势或蒙皮求值失败。失败时不消费输出。

无骨架的 evaluateBlendTree1D 适合相同关节覆盖的片段预览，不会从模型取得绑定姿势。控制器的 transitionProgress() 本身不产生跨状态混合；本配方也不将通用 AnimatorPlayback 自动改成混合树模式。
