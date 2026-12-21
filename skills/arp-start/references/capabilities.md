# 开发能力索引

## 用示例学习引擎

从 arp-start 目录运行 `python scripts/coverage.py --demo <名称>`。先用 `--scope sample` 复现示例，再用 `--scope project` 找独立项目配方，制作或诊断用 `--scope tool`。这些命令只查询本包，不运行其他 Skill。

| 名称 | 先看示例哪里 | 迁移到新项目时要验证什么 |
|---|---|---|
| skyrelay | logic.arp 的单步 cue，Sky::tick 和 Sound::tick 的消费 | 动画按时间推进，特效和音效只触发一次；字形来自字体资源，分数来自玩法 |
| copperlight | 波次脚本与开场音频的资源身份 | 分开改规则与素材，独立发布后分别验证游戏结果和包内资源，勿复制专用宿主 |
| dockshift | route、Course::step、Character::sample 与 PbrStage | 用物理位置驱动角色，材质和动作单独预检，最后验证碰撞与画面对齐 |

例如 `python scripts/coverage.py --demo skyrelay --module renderer --scope project` 找到独立粒子配方。先按返回的 guide 验证发射和退役，再把单步事件接到自己的发射器。不要将示例的粒子总数作为新游戏的成功条件。

## 先选交付路径

| 目标 | 可直接使用的输入 | 不要假定 |
|---|---|---|
| 准备 Windows 制作环境 | [arp-environment](../../arp-environment/SKILL.md) 探测工具链并安装缺失组件 | 当前终端的 PATH 可能未更新，后续使用脚本返回的路径。 |
| 从源码部署 SDK | [arp-deploy-sdk](../../arp-deploy-sdk/SKILL.md) 构建、安装并编译链接独立宿主 | 构建目标成功后，还要验证安装内容和 SDK 消费端。 |
| 从空项目制作小型 2D 游戏 | [Sky Relay](../../arp-native-sdk/SKILL.md)：项目 C++ + Interpreter，组合输入、Resource、RenderGraph、动画、粒子、音频、字体与存档 | 独立宿主使用自己的游戏循环。点击拾取与双房间只回归 Window2D，Editor Play 不运行此项目宿主。 |
| 在完整游戏上改玩法 | [Copperlight](../../arp-run-debug-publish/SKILL.md)：专用宿主、地图、战斗脚本、像素 HUD、多音效、持续帧采样 | 自有的资源清单、脚本全局变量和组件预算不是所有项目的 API。 |
| 验证单项数据 | 字体 Cook、控件事件、ActionMap、关键帧插值、粒子容量、离线混音 | 单项通过不等于游戏接入。尤其不能把 UI 位图字体当作 Sprite 字体，或自行重做字体 atlas。 |
| 创建 C++ 项目宿主 | [arp-native-sdk](../../arp-native-sdk/SKILL.md)：ArpGame 1、MinGW 和 Interpreter | 原生模板的 CPU 验收不能代替完整图形游戏发布；仅用公开入口，不依赖引擎 checkout。 |
| 将角色换入 3D 关卡 | [Dock Shift](../../arp-native-sdk/SKILL.md)：用 --inspect 确认片段名，再替换 GLB、绑定动画，核对相机、姿态与两条物理回放 | 片段能采样不代表 GPU 姿态已生效，项目的物理位移与骨骼根运动需分别定义。 |
| 3D | [arp-3d](../../arp-3d/SKILL.md) 静态 GLB、五贴图材质、地形与动画角色；[arp-native-sdk](../../arp-native-sdk/SKILL.md) 的 pbr3d 独立项目；[arp-animation](../../arp-animation/SKILL.md) 蒙皮与片段 | scene3d、skinned 只读 CPU；pbr3d 通过 RenderGraph 绘制静态场景、--clip 角色 GPU 蒙皮或 --terrain-id 单瓦片地形。 |
| 原生物理查询 | [arp-physics](../../arp-physics/SKILL.md) 2D 重叠与扫掠、3D 高度场射线与落地事件；physics3d 独立项目 | 不代表所有脚本宿主都已注册物理模块。 |
| 调试与发布 | [arp-gameplay](../../arp-gameplay/SKILL.md) mixed 解释器行列号与回溯；[arp-run-debug-publish](../../arp-run-debug-publish/SKILL.md) 原生依赖、GDB 与脱离 SDK 启动 | PE 导入表不能覆盖动态插件、设备和游戏资产，必须独立启动。 |

逐项记录要交付的玩法、对应输入文件、运行时可观测结果和一个拒绝条件。跨环节组合要在同一个发布目录验证，不能拼接不同示例的成功记录。

## 按任务选 Skill

| 制作环节 | Skill | 安装包可执行流程 |
|---|---|---|
| 1. 资产生产 | [arp-assets](../../arp-assets/SKILL.md) | PNG 图集和独立贴图；静态材质、蒙皮、动作 GLB；高度图与植被地形包 |
| 2. 资源管理与加载 | [arp-resources](../../arp-resources/SKILL.md) | 项目登记、原生包 Cook、封包、按 UUID 异步加载贴图、视口流送、租约释放和热替换回滚 |
| 3. 渲染管线 | [arp-rendering](../../arp-rendering/SKILL.md) | sprite2d 与 lit3d 项目、相机、精灵、Lambert 材质与方向光、双 Pass 阴影、FXAA 后处理、深度附件、自定义清屏 Pass、离线 Slang、RenderDoc 像素验收 |
| 4. Gameplay | [arp-gameplay](../../arp-gameplay/SKILL.md) | 项目 C++ 组件生命周期、定向事件、状态机、计时和跨场景存档；查询反射与宿主导入范围，校验和挂载 ArpScript |
| 5. 声音 | [arp-audio](../../arp-audio/SKILL.md) | WAV/MP3 制作与循环点、项目混音、音量组、距离衰减、声像与事件；设备输出单独验收 |
| 6. 特效 | [arp-vfx](../../arp-vfx/SKILL.md) | sprite2d 项目精灵粒子资源、发射与退役、跟随、排序、直通 Alpha 和容量检查；点击拾取与 Copperlight 的事件触发 |
| 7. UI | [arp-ui](../../arp-ui/SKILL.md) | 原生项目菜单、计分 HUD、焦点与分辨率适配，字体 Cook、绑定和缺字诊断；单独验证 Button、Slider、TextInput 交互 |
| 8. 动作 | [arp-animation](../../arp-animation/SKILL.md) | 独立 sprite2d 项目的图集序列帧、帧事件、循环和完成事件，Copperlight 的脚本控制，位移关键帧、骨骼片段、Controller 触发与一维混合 |
| 9. 输入管理 | [arp-input](../../arp-input/SKILL.md) | 项目 C++ 键位重绑、UI 消费、手柄与触摸事件回放、设备探测及物理联动。Window2D 支持方向键、左键与 Space/Enter 拾取动作 |
| 10. 性能调优 | [arp-performance](../../arp-performance/SKILL.md) | sprite2d 项目 CPU/GPU 持续帧、内存账本、Draw Call、负载对照；示例启动计时另计 |

| 工作流 | Skill | 公开入口 |
|---|---|---|
| 新建项目、编辑场景、保存与加载 | [arp-project-scene](../../arp-project-scene/SKILL.md) | Editor CLI、MCP |
| 2D 关卡、瓦片与碰撞 | [arp-project-scene](../../arp-project-scene/SKILL.md) | 离线检查墙体、出生点和通道。[发布 Skill](../../arp-run-debug-publish/SKILL.md) 的 tile-room 配方支持 Editor 编辑落点、动态刚体和单向传送门 |
| 动态 HUD、区域任务、道具、存档与重启恢复 | [arp-run-debug-publish](../../arp-run-debug-publish/SKILL.md) | tile-room 的 quest.arp + quest.json 示例：到达目标格才消耗钥匙，用 quest-hud.json 验证撞墙、任务推进和恢复。仅单目标和单检查点，不提供通用场景快照 |
| 游戏网络与本机联机 | [arp-network](../../arp-network/SKILL.md) | HTTP 路由、双客户端 TCP 持久会话、版本化消息、权威快照、断线与重连 |
| 运行、调试与发布 | [arp-run-debug-publish](../../arp-run-debug-publish/SKILL.md) | Editor CLI、MCP、示例宿主 |

首版开发包面向 Windows MinGW/Vulkan。Window2D 提供独立运行、发布和显式配置的 Editor Play/Stop。3D 项目支持制作和往返校验。

各环节的 Skill 写明已验证范围和场景接入依赖。计划完整游戏时，逐项确认游戏宿主是否具备玩法、设备、显示和性能采样入口。
