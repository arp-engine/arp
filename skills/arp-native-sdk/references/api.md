# ArpGame 1

Windows 建项前执行 `python scripts/project.py "$ArpRoot" --check`。ARP-PROJECT-TOOLCHAIN 表示缺少工具，ARP-PROJECT-CONFIGURE 下的 ARP-SDK-BINARY-ABI-MISMATCH 表示平台、位宽或工具链版本不一致；核对 --list-profiles 的 sdkTarget 与 PATH，必要时显式传入 --compiler。ARP-PROJECT-CHECK-LINK 表示最小宿主未能编译或链接，查看随附编译输出，核对头文件和静态库是否来自同一安装包。成功回执含 linkedProfile=minimal；另加 --compile-headers 才会逐个编译该平台公开头。运行库部署和图形设备仍须用目标游戏验证。

### 原生回调的生命周期

包含 `core/concurrency/callback.h`，链接 `ARP::Game`。独占接收端使用 `arp::core::Callback<签名>` 并移动交接。多个接收端需要同一份状态时使用 `arp::core::SharedCallback<签名>`，复制不会克隆捕获的对象。直接传入闭包，在准备阶段构造，不要每帧重新包装。先用 `if (callback)` 检查空值。共享所有权不保证线程安全，场景回调仍在场景线程执行。不要让长期保存的闭包按引用捕获栈变量，或反向强持有注册它的对象。

例如，在 minimal 项目 main 中，两个订阅者共享计数器。把第二次调用前的 onPickup 置空改为 onBonus 置空，空值检查应返回 1。恢复原行后应返回 0。最后一个句柄置空后释放捕获的状态。更新回调头文件后，重编宿主及传递这些类型的模块，不要混用新旧二进制。

```cpp
arp::core::SharedCallback<int()> onPickup(
    [score = arp::core::makeUnique<int>(0)] { return ++*score; });
auto onBonus = onPickup;
if (!onPickup || onPickup() != 1) return 1;
onPickup = nullptr;
if (!onBonus || onBonus() != 2) return 1;
onBonus = nullptr;
```

### 场景与工程

[换父节点与层级激活](../examples/project/README.md#换父节点与层级激活)：场景所有者线程在两次更新之间修改层级。object.set_parent_object(parent) 和 main_scene.reparent_objects(object, parent) 都保留局部变换。检查 bool 后再使用新层级。跨场景、空引用、根节点换父及循环挂接拒绝；destroy_object_ref 也不接受外部场景对象。对象编号只在所属场景内解析。跨场景传业务数据，不能把旧对象指针当新场景的引用。

ArpScript 用字段 `obj.local_transform` 取值，修改副本后调用 set_local_transform。世界变换是方法 `obj.world_transform()`，写入时检查 set_world_transform 返回值。child_at 从 0 开始，可能返回 nil；本例只比较小数量，将 child_count() 的 uint32_t 显式转为 int。不要按此方式缩窄通用对象 ID。

项目 C++ 组件可以在构造函数中用 `Component(UpdateHooks{false, true, false})` 仅订阅固定更新，三个标志按顺序对应 onUpdate、onFixedUpdate、onLateUpdate。在场景线程构造，创建后用 `updateHooks()` 查询。默认构造订阅三项，显式 `UpdateHooks{}` 三项都关闭。标志只影响场景调度，不改变启停、事件、销毁、渲染提取或组件预算，也不拦截 C++ 直接调用。脚本组件沿用模块声明，不能在运行时改写阶段。更换 SDK 后重编所有组件和宿主。

仅项目 C++：在同一个存活的 Scene 内，`world.structureRevision()` 可检查对象与组件成员及遍历顺序是否仍可复用。对象或组件增删、重挂、身份恢复使版本失效。每次可能改变结构的脚本回调后重新校验，跨场景不要比较版本号。版本未变也要重新检查本轮预算、待销毁、启用与父链激活状态。变换更新不会改变结构版本；渲染提取仍须遵循 `world.renderContextIdentity()->revision()` 的失效规则。更新 SDK 后用匹配的一套头文件和静态库重编宿主。

使用 C++20、`find_package(ArpGame 1 CONFIG REQUIRED)` 和 `target_link_libraries(MyGame PRIVATE ARP::Game)`。只链接公开聚合目标，不要自行拼静态库顺序，不要依赖 ArpGamePrivate。工具链版本、平台、指针宽度不符时配置报 ARP-SDK-BINARY-ABI-MISMATCH。使用装包时的配置。ARP_GAME_RUNTIME_FILES 是需部署的运行库，ARP_GAME_SHADER_DIR 是离线工件根；没有图形工作的模板不复制着色器。

| 模板 | 公开入口 | 使用约束 |
|---|---|---|
| dock3d | `physics/3d/physics_world.h`、`resource/mesh_asset_resources.h`、`renderer/pipeline/scene_pbr_producer.h`、`renderer/world/animation/animation_pose_capture.h` | 先按 UUID 导入静态与动画 GLB，接纳嵌入纹理并校验材质。蒙皮与静态代理共享显式 Prototype opt-in 的 ScenePbr 几何；纹理和材质就绪后才能建管线。物理世界在所有者线程固定步进，读取实际姿态后更新代理。GPU 槽就绪后提交，关窗等待 drain。 |
| skyrelay | `script/runtime/script_session.h`、`2d/scene_sprite_extractor.h` 的 SceneSpriteExtractor::extractLive、`ui/ui_bitmap_font_resource.h`、`resource/audio_playback_registry.h`、`renderer/scene_2d_pipeline.h`、`core/io/versioned_yaml_store.h` | 主线程拥有 Scene、脚本域、输入、混音注册和帧图。脚本域先于 Scene 销毁；音频回调停止后才能释放资源。只在启动和退出等待文件工作线程。 |
| minimal | scene/scene.h，Scene.createObject、update、extractTraversalSnapshot、refreshTraversalSnapshot | 主线程推进，检查结果，场景拥有对象，销毁后指针失效。刷新会替换指定快照并复用容量；不得跨刷新持有节点引用。 |
| physics2d | physics/2d/physics_world_2d.h，PhysicsWorld2D.step | 明确设置容量、重力和固定步长，在步进外创建刚体和碰撞体；句柄只用于原世界 |
| component | scene/script_component_module.h、scene/script_world_bindings.h、scene/scene.h | 在世界所属线程按 install → load → bind → add_component 注册，Scene::fixedUpdate 和 update 触发生命周期。场景拥有组件，模块共享会话。跨帧用对象 ID 重新查找，销毁对象后不再使用实例引用。 |
| tilemap | 2d/tile_resources.h、2d/tile_map_runtime.h、resource/resource_manager.h | 先由 Resource 加载图集、精灵、可选动画、瓦片集和地图。TileMapRuntime 持有资源句柄并借用物理世界，在步进外 updateResidency，然后 extract。先释放运行时，再释放物理世界和资源管理器。最多 16 个驻留区块，碰撞来自瓦片集而非图像像素。静态版 1 最多 256 个分层绘制项，动画版 2 最多 2048 个。 |
| scene3d | 3d/camera_parameters.h，Scene.setWorldTransform | 相机数据和场景对象分别管理，提交变换后再读取世界坐标；没有提交 GPU 工作 |
| pbr3d | resource/gltf_material_resources.h、renderer/scene/surface_mesh_resource_capture.h、renderer/pipeline/scene_pbr_producer.h、renderer/postprocess/display_transfer_renderer.h | 五贴图 GLB。主线程建立不可变资源快照和窗口管线，frameInputsReady 后再向帧图写入该帧，持有资源直至 GPU 完成；不支持在线替换 |
| physics3d | physics/3d/physics_world.h、3d/terrain/terrain_physics_binding.h | createPhysicsWorld、init 后绑定 TerrainAssetResource::snapshotSurface，按显式边界和 physicsGridResolution 建立碰撞体。回调只写入原子标记。先解绑监听器、销毁刚体、清除地形，再销毁世界 |
| pbr3d --terrain-id | resource/internal_asset_package.h、resource/terrain_asset_resource.h、3d/terrain/terrain_streamer.h | 加载阶段以 InternalAssetPackageReader::load 发布应用的 .arpkg，查询 Ready 地形，snapshotSurface 为构网器保活地表。单瓦片、LOD0、单材质、无权重或植被；先按顶点索引预算校验，生成后冻结提交 TerrainProxy，不在帧循环内解包 |
| pbr3d --clip | resource/mesh_asset_resources.h、renderer/scene/skin_mesh_resource.h、renderer/world/animation/animation_pose_capture.h | AnimatedMeshSourceResource::clip(index) 返回与原资产共享所有权的片段，越界为空。PreparedClipSampler 不能用副本；播放器借用同一资产。权重和逐帧姿态共享同一 rig，addPass 接收该帧的蒙皮包；不可只替换网格或骨架 |
| mixed | scene/script_world_bindings.h，script/runtime/script_session.h | 每个世界单独持有 ScriptSession。先安装 arp_scene，再 build 和 call，检查返回类型和 diagnostic |
| skinned | resource/mesh_asset_resources.h，assets/animated_mesh_source_import.h，animation/skinned_mesh_player.h | 带预算的 animated-glb-source/1。一个 Resource 持有不可变网格、骨骼和片段，每个对象单独持有播放器。先销毁播放器，再卸载或替换资源 |
| sprite2d | 2d/sprite_draw_plan.h，renderer/scene_2d_pipeline.h，renderer/render_graph/render_graph.h，platform/render_system.h，platform/renderdoc_capture_scope.h | 部署项目内 scene_2d_sprites 工件。主线程加载 Resource，准备图集，按帧声明图资源，使用真实提交完成信号呈现；停止时先释放图引用，再有界排空 GPU |
| audio | audio/audio_importer.h、resource/audio_package.h、audio/audio_system.h、audio/audio_cue_presenter.h、resource/audio_clip_resource.h、resource/audio_playback_registry.h | 制作工具用 importAudioMemory 和 writeAudioPackage，或用 writeEncodedAudioPackage 保留源字节。运行时先用 Resource 取得就绪的音乐和提示音，再注册事件。离线 render 与设备回调互斥；PCM 保持到播放完成，先销毁播放器再释放资产 |
| ui | ui/ui_document_resource.h、ui/ui_document.h、ui/draw_plan_lowerer.h、renderer/gui/bitmap_text_resolver.h、renderer/ui/gui_renderer.h | 从文档资源实例化控件，按 sourceId 绑定数据与焦点，解析字体，声明图集和索引图依赖，在叠加 Pass 中录制 |
| network | network/socket_runtime.h、network/io_context.h、network/io_service.h、network/transport.h、network/http/session.h | SocketRuntime 覆盖整个网络生命周期，io_service 在 worker 运行，所有者线程 dispatch。每连接一个会话，async_close 完成后再释放，退出时 shutdown 并 join |
| sprite2d --animation loop | 2d/sprite_resources.h，2d/sprite_animator.h | 先载入每个切片，再创建 SpriteAnimationResource。主线程 play 后按游戏秒数 advance，逐条消费 events()，再用 sprite() 更新绘制计划 |
| sprite2d --particles 1 | 2d/particle_emitter_component.h，2d/scene_sprite_extractor.h | 加载 SpriteParticleEffectResource，configureEffect 绑定粒子空间，burst 后固定步读取 telemetry()。提取与绘制容量需覆盖所有精灵及粒子 |
| lit3d | renderer/pipeline/basic_forward_pipeline.h，renderer/pipeline/basic_forward_contract.h，renderer/materials/texture_upload.h | 主线程用 Resource 取得网格、贴图、Shader 和材质。createGraph 后 registerMesh；帧槽空闲后 addPass，RenderGraph 管理颜色与深度，按提交完成回收 |
| lit3d --fxaa | renderer/postprocess/fxaa_renderer.h | 独立 ShaderPackageResource；create 后 prepareInput 预绑定双槽，addPass 读取受光颜色，写入不同的最终目标。与受光 Pass 共用一张图和提交完成凭据 |

按 [mixed.cpp](../examples/project/mixed.cpp) 的顺序创建 MainSceneRegistry、Scene、ScriptPluginRuntimeScope、ScriptSession，按相反顺序销毁。ScriptWorldBindings::install 给主场景和注册表提供版本匹配的服务并加载 arp_scene。失败时丢弃整个候选世界，不要重用半注册的 scope。只在世界所属线程加载和调用；重建世界后禁止复用原脚本实例或对象引用。脚本入口见 [logic.arp](../examples/project/logic.arp)，在创建阶段通过 main_scene.create_object_ref 创建对象，返回的引用不拥有原生对象。此模板不自动注册所有组件工厂。

[mixed2d.cpp](../examples/project/mixed2d.cpp) 另外由宿主持有 PhysicsWorld2D，使用 ScriptWorldBindings::install2D 一次安装场景和物理服务，不要先调用 install。向 ScriptComponentModule::load 声明 arp_scene 和 arp_scene2d，绑定场景，调用 count_targets 时用 C++ double 表达脚本 float。模块和注册作用域不能比物理世界活得更久。

### 场景依赖封包

见 [levelpack](../examples/project/README.md#场景与材质依赖封包)。在制作线程使用 scene/scene_asset_package.h 的 buildSceneAssetPackageEntry。输入为场景 UUID、SceneDocumentResource::encode 生成的 v2 文本、已注册的 SceneComponentFactory、字节与对象上限。成功写入单主场景条目，固定文档路径 scene.yaml，元数据路径 resources/scene.arpres.yaml；失败返回 false 与诊断，不替换上次成功的条目。这个函数不写磁盘，不查找依赖文件，不生成缺失材质。

- 反射生成依赖声明；调用者须提供匹配的资源条目。准备目录中写入与检查时相同的文档，使用 AssetPackageClosureService::prepareIndex 校验，再用 StagedDirectory 发布到新目录。ARP-PACK-OUTPUT 检查路径和是否已有目标包。
- ARP-SCENE-PACKAGE-DOCUMENT-TYPE-ID-OR-CONTRACT 检查编码时使用的 UUID、格式及对象预算。ARP-SCENE-PACKAGE-DEPENDENCY-BINDINGS 检查场景与元数据是否来自同一次构建。
- 运行时先 inspect，再 load 和 restoreRuntimeRoot。ARP-PACK-CLOSURE 检查文件缺失或内容变化，ARP-PACK-LOAD 检查资源类型、依赖与解码诊断，ARP-PACK-BINDING 核对目标对象和材质 UUID。文件校验不是资源就绪证明。

### 异步包请求

[异步加载与取消](../examples/project/README.md#异步加载与取消) 使用 resource/internal_asset_package_loader.h。宿主在 ResourceManager 所有者线程建立 CompletionQueue 和 FileService，使用只读 NativeDirectoryFileBackend 与 MountedFileBackend。请求的 directory 相对挂载根，origin 指定 MountedResource 和挂载代次。不要把绝对路径传给此挂载。

1. AssetPackageLoadRequest 显式给出元数据大小、资源数、读取次数、单文件、总读取与解码预算。requiredClosurePath 非空时，清单必须声明同一路径，否则返回 PACKAGE-IO-CLOSURE-REQUIRED。默认空值沿用包自身声明。文件校验不是数字签名。
2. submit 返回 Accepted 只表示已入队。其他状态不承诺回调。每次已受理的请求都要派发至终态，在此之前保留回调上下文、资源管理器、队列、文件服务和挂载。取消不会立刻释放这些对象。
3. 检查结果的 resource.success 和 telemetry.committed，再查资源 ready。异步的是文件获取，计划和最终接纳仍在所有者线程。错误时同时保留 diagnosticId 和 resource.diagnostics。新资源管理器中失败不能留下场景或材质记录；已有资源的更新语义另行验证。
4. 取消后派发至完成，再使用新令牌重试。所有请求处理完毕后才关闭服务与队列。示例的超时只请求取消，不会在回调仍可能访问状态时提前返回。

### 整包更新

[更新场景资源包](../examples/project/README.md#更新场景资源包) 使用独立 ResourceManager 准备同 UUID 的下一版场景和材质。候选加载 committed=1 只表示资源对候选管理器可见，不是主场景已切换。不要跨管理器传递资源句柄。候选失败时销毁它即可，原管理器的记录不变。该方案要求同时容纳两版资源，需分别预算。

提交前检查项目对象及绑定，提交后先注销并销毁旧场景，再卸载场景和材质，不能在管理器销毁后访问句柄。ARP-PACK-SWITCH 表示场景注册或切换失败；ARP-PACK-RETIRE 发生在换根之后，不能当作未提交回滚。此例只演示一个 CPU 场景包在帧边界的替换，不是单个资源的 reloadResource、磁盘覆盖、自动更新或在途 GPU 资源回收。

### 文件关卡

项目级示例见[从资源文件切换关卡](../examples/project/README.md#从资源文件切换关卡)。这是本地主机文件的同步加载示例，安排在关卡准备阶段，不在逐帧回调中读文件。使用已制作的 arp.scene-asset v2 文档，不将任意 YAML 解释为场景。

- 引入 scene/scene_asset_resource.h 与 scene/scene_component_persistence.h，先向 SceneComponentFactory 注册 registerScenePersistence。每关显式给出资源 UUID、文件路径、文档大小上限和对象上限。本例每关 64 KiB、32 个对象，是项目预算。资源 ID 不等于运行时 SceneId。
- 调用 ResourceManager::load<scene::SceneAssetResource>，检查 success 和 diagnostics；再按同一 UUID 调用 find 并检查 ready。创建具有独立 SceneId 的 Runtime Scene，用资源的 restoreRuntimeRoot 写入新场景。失败时不提交。不能对已有子对象或附加组件的根重复恢复。
- ARP-LEVEL-LOAD：先看 Resource 原始诊断。缺文件时核实发布目录 assets；ARP-SCENE-ASSET-YAML 检查语法；ARP-SCENE-ASSET-CONTRACT 核对 UUID、类型、版本及对象约束。ARP-LEVEL-RESTORE 核对反射字段和组件持久化注册。ARP-LEVEL-SPAWN 是本项目的规则，不是引擎通用要求。
- 第二关准备失败时不改动活动根。示例更新原场景一次后退出 2，修复文件再启动；不代表同一进程内热重载。示例不处理依赖资源闭包、Cook、异步流送或图形资源。

### 主场景注册表

[切换示例](../examples/project/README.md#主场景切换与取消) 使用 ARP::Game 的 scene/main_scene_registry.h。ScriptWorldBindings::install 在装入 arp_scene 时注册初始场景。MainSceneRegistry 不拥有场景；宿主在所有者线程维护它们，并在释放前注销。主场景、注册表和脚本作用域的生命周期要覆盖全部脚本调用。

- bindFactory 同时提供创建和释放操作。创建时为每个新场景绑定组件模块。ARP-VISIT-FACTORY 检查工厂、宿主容量和模块注册。未注册对象的请求会失败。ARP-VISIT-REQUEST 检查归属。
- request_main_scene 成功仅表示 pending 已设置。帧边界 commit 后再读取 active()，generation 在实际换根时增加；重复提交同一根不增加。ARP-VISIT-EARLY 或 ACTIVE 检查提交时机和传入脚本的对象。不能把导入的 main_scene 当作自动重绑定的变量。
- 销毁回调只释放宿主拥有的对象，不能重入注册表更改场景；返回 false 必须保持原对象存活，注册表会恢复成员、活动根、待提交请求和代次。销毁候选场景会取消对应请求。销毁活动根不会自动选择另一个场景。ARP-VISIT-RELEASE 检查是否已切回、对象归属和工厂返回值。
- 销毁后不得继续解引用旧场景或旧对象。跨帧引用先验证 native_reference_alive()；跨场景保留可序列化业务数据，不复用原场景的对象编号。

### 组件身份

跨接口比对同一对象或组件时，直接比较两个原生 ID，不转成脚本 int 或浮点数。见 component 模板的 component_by_id：逐个检查组件的 component_id()，找不到时报告 ARP-COMPONENT-STALE。只在同一场景生命周期内使用这些 ID。

[组件停用与重新挂载](../examples/project/README.md#组件停用与重新挂载)：create_component 返回可空的 Component，适合调用 set_enabled、is_enabled、owner_id 和 component_id。要读脚本字段，使用 add_component 返回的脚本实例或按类型 get_component。不要把这两类返回值混用。

只在已知本例布局时用 component_count 和 component_at 查槽位；增删后重新查询。将 owner_id() 直接交给所属场景的 find_object，component_id() 直接交给所属对象的 remove_component，不转成脚本 int。移除成功后立即丢弃旧引用。本例在两次场景更新之间移除；派发中请求移除可能延后销毁，不要假定同一回调内就能复用实例容量。

### 2D 接触派发

[路径查询](../examples/project/README.md#mixed2d-射线与形状扫掠)：在世界所属线程、步进之外，调用 physics_world.raycast_into(origin, travel, filter, hits) 或 shape_cast_into(shape, origin, angle, travel, filter, hits)。travel 是位移；命中按 fraction 升序，平局按碰撞体索引排序。PhysicsQueryBuffer 由调用者持有，下次向同一缓冲区查询会覆盖记录。hit(index) 返回值副本，不保活场景对象。先检查 count()，原生越界会抛出 ARP-PHYSICS2D-QUERY-INDEX，解释器可能只报告 host callable threw。示例在脚本层先报 ARP-MIXED2D-INDEX。查询失败不要当作无命中。只在对应场景解析 objectId；无场景绑定或对象已销毁时跳过，不按名字补找。

--cast、--contact 和 --hooks 都用 SceneComponentFactory::add 和 Scene::setComponentFactory 提供 RigidBody2DComponent。后两者在所有者线程每次调用 PhysicsWorld2D::step 前记录 beforeStep，成功后调用 afterStep、synchronize。不要把事件 a、b 的碰撞体句柄当作场景对象编号。

通过 ARP::Game 引入 `2d/scene_contact_batch.h`，在步进循环外构造 `arp::physics2d::SceneContactBatch batch(config.maxEvents)`。每次成功步进后调用 `batch.collect(world, level)`，传入同一物理世界和关联场景。返回 nullptr 表示成功。每对绑定对象产生两条 target/other 互换的事件；任一 objectId 为 0（例如地图块）则跳过该对。按碰撞体对派发，不按对象合并。events() 借用结果，下次收集前消费。

- [首次接触](../examples/project/README.md#mixed2d-刚体与接触事件)：筛选 Mover 接收的进入事件，调用一次项目规则。
- [组件回调](../examples/project/README.md#mixed2d-碰撞与触发回调)：先用 fixedUpdate 启动组件。非空批次交给 `level.dispatchPhysicsEvents(batch.events(), step)` 一次，检查返回结果和诊断。回调可能改变场景，之后通过 ID 重新查找对象。
- 收集失败时整批为空。ARP-PHYSICS2D-EVENT-BUDGET：输入事件数超上限。ARP-PHYSICS2D-COLLIDER-STALE：碰撞体已失效。ARP-PHYSICS2D-EVENT-OBJECT：非零编号无法解析，检查场景和删除顺序。ARP-PHYSICS2D-EVENT-TYPE：事件类型无法映射。停止本步派发并报告原诊断。

**脚本精灵。** [mixed2d 脚本精灵与粒子](../examples/project/README.md#mixed2d-脚本精灵与粒子) 通过 ARP::Game 引入 2d/scene_component_factory.h。registerSpriteComponents(factory, resources, animationEvents, particles) 只注册精灵、动画、粒子，预算必须为正，重复注册拒绝。完整 registerScene2DComponents 已包括这三种，不要叠加。资源管理器比工厂和场景长寿。先加载精灵，再加载动画和特效。主线程调用 play_resource、configureEffect 和 burst。提交提取结果前检查 fixedUpdate 和 SceneSpriteExtractor 的返回值。脚本安装仍需 install2D 的物理服务。

**向自己的 CMake 目标加入规则。** 以构建期项目代码交付时，在项目根目录放 logic.arp 和 [logic.h.in](../examples/project/logic.h.in)，采用 [CMakeLists.txt](../examples/project/CMakeLists.txt) 中 mixed、mixed2d 和 skyrelay 共用的嵌入步骤：

1. 通过 CMAKE_CONFIGURE_DEPENDS 追踪脚本，file(READ) 读入 GAME_SCRIPT。脚本名改动时这两项一起改。保留 ARP-PROJECT-SCRIPT-DELIMITER 检查和 configure_file 的 @ONLY，生成到构建目录，目标私有包含该目录。
2. 在宿主包含生成的 logic.h，按模板把 gameScript 交给 ScriptSession::build 或带组件的 ScriptComponentModule::load。嵌入的是脚本源文本，仍需检查解释器诊断、解析入口、核对返回类型。示例工具的 ARP_CHECK_SCRIPT_SOURCE 分支只用于开发期检查可信输入，不能直接当游戏发布逻辑。
3. 故意改错一个入口名称，重新 build、install，在新发布目录验证入口解析失败。修复后只修改脚本再次构建，确认行为变化。把发布目录移到项目外，确认没有散装 .arp 也能运行。项目代码的嵌入不代表可热更新；外部资产仍需公开的 Resource 加载路径。

## Resource 生命周期

**凸形与查询快照。** [mixed2d 多边形](../examples/project/README.md#mixed2d-凸多边形与命中列表)在已安装 arp_scene2d 服务的物理世界中执行。ShapeDesc.set_points 只接收有限的 Vec2 列表；当前凸形要求 3 到 8 个不同的局部顶点，严格凸、逆时针，不重复首点。ARP-PHYSICS2D-CONVEX-HULL-CHANGED 表示构造凸包会丢失输入点，检查重合或过近的顶点，不静默删点或改绕序。

overlap_hits(shape, position, angle, filter)、raycast_hits(origin, translation, filter) 和 shape_cast_hits(shape, position, angle, translation, filter) 返回独立列表；translation 是位移，不是终点。命中记录不延长场景对象生命周期。需要复用缓冲区时用对应的 *_into 方法，下一次写入会替换原结果。查询失败应读取物理世界诊断并停止使用本次结果。

**2D 关节。** [mixed2d 关节练习](../examples/project/README.md#mixed2d-关节与刚体姿态)在模拟线程注册 2d/physics_components.h 的 RigidBody2DComponent 和 Joint2DComponent。initialize_joint(a, b, desc) 要求不同的有效端点、同一世界、未初始化的关节。不要用编辑态组件执行模拟。距离关节需要正长度；滑动轴 localAxisA 必须为单位向量；下限不能超过上限。失败时检查物理世界和脚本两层诊断。

set_pose(position, angle) 改变物理姿态，角度用弧度。body_state 返回位置、角度、速度和角速度快照。只读位置可向 position_into 传入已创建的 Vec2，不要接收它的返回值。先确认组件还存活；失效的刚体读取会报 ARP-PHYSICS2D-BODY-STALE，不能当作原点。先同步再提取场景，销毁场景后再释放物理世界。

**计时与暂停。** [mixed2d 时间练习](../examples/project/README.md#mixed2d-计时器与补间)的主线程持有 core/time/game_clock.h 的 GameClock，生命周期覆盖脚本模块及场景。arp_scene2d 暴露 setPaused、paused、setTimeScale、ticks。时间缩放必须有限且非负，零缩放不等同暂停：暂停还冻结已积累的未执行步。advance 预先记入本批步数，在批内使用逐步序号，退回未执行步后才把 ticks 当作执行总数。

scene/runtime_components.h 的 TimerComponent.start_timer(seconds, repeat, event) 需要正的有限周期和非空事件名。重新启动替换原计时器，停用会取消，暂停不要停用组件。检查 fixedUpdate 和 dispatchEvents 的诊断；ARP-TIMER-SCENE-EVENT-CAPACITY 表示事件未能入队。TweenComponent.start_tween(seconds, from, to, unscaled) 需要有限端点和正的有限时长。先检查启动返回值，再查询 value 和 completed；未启动也可能返回 completed。

**脚本场景文字。** 在 [mixed2d 计分牌](../examples/project/README.md#mixed2d-脚本计分牌与中文字体)中，主线程先从脚本取得文案及动态字符域，再按 SpriteAtlasResource、UiBitmapFontResource、SpriteResource、SpriteFontResource 顺序加载和绑定。组件工厂传入 ResourceManager 提供者，用 SpriteTextEditorProperties 绑定 fontResourceId。只有注册脚本模块、未绑定字体时，不能拿 set_text 的返回值证明文字已画出。检查 layout().glyphCount()、提取条数及实际捕获。

set_text 接受 UTF-8 字符串，失败时停止发布该更新。set_layer 使用整数层，set_tint 接收 Vec4 RGBA。标签改变后重新计算锚点。场景、提取快照和 GPU 工作使用完字体之前保持资源有效。ARP-SIGN-GLYPH-MISSING 后的码点表示脚本已声明、字体缺失；ARP-MIXED2D-TEXT 表示运行文本未被接受，检查脚本字集、字节预算和支持的排版范围。

**脚本声音。** [mixed2d 声音练习](../examples/project/README.md#mixed2d-脚本音效与停止)在宿主线程依次建立 ResourceManager、AudioSystem、AudioPlaybackRegistry 和 Scene。用 `resource/audio_source_component.h` 的 `AudioResourceSourceComponent(playback)` 注册同名工厂。先在管理器加载 AudioClipResource，再把资源 UUID 和 `int(audio::AudioBus::Sfx)` 传给脚本。play_resource(id, volume, bus, loop) 和 set_bus_volume(bus, volume) 都要检查返回值，音量限 [0,1]。返回 true 代表命令已提交，不保证设备已经发声。

脚本 stop_playback 继承自 `audio/audio_components.h` 的 AudioSourceComponent。发出停止请求和混音完成是两件事。组件销毁后仍由登记表跟踪声音，直到混音器确认完成。卸载报告 `resource unload deferred until lifecycle consumers stop` 时，保持管理器、登记表与混音器存活，待混音推进后重试；不要在回调内访问管理器或阻塞等待。退出前销毁场景、排空命令并停止设备，再销毁登记表、混音器和管理器。旧构造方式 (resources, audio) 要求宿主持有常驻资源至混音器停止，不能用于播放中卸载。

controls 使用 input/input.h、platform/input_bridge.h、platform/window.h、ui/ui.h 和 physics/2d/physics_world_2d.h。主线程读取窗口事件、手柄样本后由 UI 先分发，按原事件顺序提交消费向量，然后按玩家槽查询动作并推进刚体。rebindAction 保持动作种类，下一帧生效。控制器及触摸预算默认 0；手柄断开传中性快照，失焦清除触点。模板的 --check 为合成帧，--devices 在 Windows 上只做设备探测。

gameplay 使用 scene/scene.h、scene/scene_state_machine.h、core/time/timer_service.h、core/io/versioned_yaml_store.h。组件由宿主的 Scene 持有，更新预算包含每个对象及根的 Transform。先 update 启动，再 queueEvent、dispatchEvents；回调中新入队的消息留至下一次派发。SceneStateMachine::apply 返回非空诊断时不改变状态。销毁对象前后不得复用借用指针；onDestroy 撤销定时器及 owner。存档只传递结果数据，用 take 在所有者线程取得完成结果。模板的等待循环只用于离线命令。

cooked 使用 resource/cooked_resource.h、resource/resource_domain.h 和 resource/prefab_asset_resources.h。按 AsyncRuntime、ResourceManager、ResourceDomain 顺序创建，注册后按完整 id、type、version 异步获取。只在资源域所属线程 dispatch 和读取回调结果。acquireAsync 接纳请求不等于完成。游戏帧中不可阻塞等待；最后一次使用后释放 lease 再 collect，close 返回 Closed 表示关闭完成，不能按通用 success() 判断。

CPU Streaming：在 2d/scene_2d_streaming.h 调用 Scene2DStreamingPlanner::planGrid，输入单张地图的世界空间网格、正交视口、显式预加载边距和驻留块上限、当前真实驻留坐标。先检查 ok()，超预算时不执行部分计划；按 unload 释放并 collect，keep 保留租约，load 用分块对应 UUID 申请。完成后核对所有目标块就绪再更新驻留表。示例按 3×1 格、每块边长 16、视口 16×8、预加载边距 0、驻留上限 2 执行。块数上限不替代资源域的字节预算。该接口不生成绘制队列、无需伪造渲染句柄，后续 GPU 资源仍需接入 RenderGraph。

skinned 项目用 AnimatedMeshSourceResource 并显式传入文件位置、场景索引、几何和动画预算；ResourceLoadContext 可进一步收紧解码上限。初始化阶段加载并检查句柄。SkinnedMeshPlayer.update(clip, seconds) 计算姿态，不改写原网格，循环播放另用 updateLooping；播放器只借用资源中的 asset，资源换代后应重新查询并重建。不要跨线程并发修改同一播放器或在逐帧循环中解析 GLB。

在资源所有者线程的安全更新点调用 resource/resource_manager.h 的 ResourceManager::reloadResource，传同 UUID 的新对象与上下文。这里是显式的同步冷路径，不是目录监视器。ResourceLoadContext.commitGate 在加载前及提交前检查；示例 ClipRequirement 在候选解码后试播当前片段，拒绝无法继续播放的更新。回调上下文必须活到调用结束。失败时检查 diagnostics、保留原句柄；成功且 unchangedContent 时也保留；实际提交后旧句柄失效，按 UUID 重新 find、核对 generationOf 并重建播放器。只有所有借用旧数据的消费者均结束后才调用 releaseRetiredResources。示例不涉及 GPU 在途资源、依赖树整体换代或热路径 IO。

两个带素材的模板在初始化阶段同步加载，不能把导入移进逐帧循环。资源路径用 core/io/filesystem_path.h 的 FilePath::utf8 从宿主路径转换。ResourceManager 持有资源；load 结果必须成功，find 得到的句柄必须 ready 才能取值。卸载或重载后重新查询，不持有越过资源生命周期的指针。

- [2D 项目](../examples/project/physics2d.cpp)：SpriteAtlasResource 接收 UUID、元数据、PNG 和 16 MiB 预算。元数据声明像素尺寸、直通 Alpha、nearest、切片名和矩形；模板按名称取切片，不根据图片内容猜测。
- [3D 项目](../examples/project/scene3d.cpp)：默认 MeshGlbSourceDesc 指定严格几何子集和导入预算，保留源身份。--scene 使用普通静态 GLB，先加载网格，再通过 resource/gltf_material_resources.h 的 admitGlbTextures 批量发布实际引用的贴图。只在加载阶段解码，核对代际和颜色空间后使用 TextureResource。预算是模板上限，不是引擎默认值。未提交 PBR 绘制、蒙皮或动画。

示例脚本是构建期项目源码。游戏素材从 Resource 导入和加载，持久图形资源导入 RenderGraph，临时资源由图声明。发行包内为编译依赖安装的其他头文件不自动成为公开接口。

## 浏览器存档

仅 Emscripten 浏览器主线程。引入 `core/io/browser_save_slot.h` 和 `core/io/versioned_yaml_store.h`，链接 `ARP::Game`。实例持有一个键，不能复制；同源 IndexedDB 数据库为 `arp.saves`，版本 1，存储区 records，值是 YAML 的 Uint8Array 字节。键用非空可打印 ASCII（不含空格）。为项目、玩家、槽位指定不同键。

```cpp
core::io::BrowserSaveSlot slot("MyGame/user1/score.yaml", 4096,
    core::io::VersionedYamlStore<Record>::validateContents);
core::io::AtomicFileResult result;
```

`load()` 和 `save(yaml)` 返回是否受理。失败查 `diagnostic()`，不发起并行请求。每个事件循环迭代尝试 `take(result)`：false 表示没有可取结果；true 只表示取到结果。读取先区分 missing、success 和错误；仅前两者允许保存。不能在主线程忙等。写入时在同一读写事务内比较上次读取或提交的原始字节，提交完成后才设置 success 和 committed。实例销毁不能证明写入成功。

- ARP-SAVE-IDB-BUSY：先取回待处理操作。ARP-SAVE-IDB-LOAD-REQUIRED 或 ARP-FILE-PRECONDITION-CHANGED：重新读取并按游戏规则解决冲突，不盲目覆盖。
- ARP-SAVE-UNSUPPORTED-CONTRACT、ARP-SAVE-CORRUPT-YAML、ARP-SAVE-IDB-FORMAT、ARP-SAVE-CONTENT-BUDGET 或 RELAY-BEST-RANGE：保留原始数据；先核对类型、版本、字节预算和游戏约束，再从有效备份恢复，或明确迁移到新键。
- ARP-SAVE-IDB-UNAVAILABLE、OPEN、BLOCKED、TRANSACTION、ABORT：检查站点数据权限、其他标签页的版本锁和存储配额。没有内存假成功。站点数据被清除或浏览器回收后不保证恢复，IndexedDB 不等于云存档。
