# 项目输入契约

Windows MinGW，C++20，链接 ARP::Game。入口是 input/input.h、platform/window.h、platform/input_bridge.h、ui/ui.h、physics/2d/physics_world_2d.h。可运行调用见 [controls.cpp](../examples/controls.cpp)。

## 建立映射

在主线程创建 WindowSystem，再创建 PlatformWindow。先销毁窗口再销毁系统。有触控需求时在泵事件前对 Windows 或 Web 窗口调用 enableTouchInput()。以 InputSystemDesc 的 maxPlayers、windowId、maxGamepads、maxTouches 建立 InputSystem。后两项默认 0，未声明容量的设备不接纳；实际设备与回放预算分别配置。

Web 要求 `Module.canvas` 为已挂载的 `#canvas`，且浏览器提供 TouchEvent 和非零 maxTouchPoints。画布无边框和内边距，不旋转 CSS 元素，设置 `touch-action: none`。返回值为零时不推断触摸可用。若超出声明并发数，平台报告 WINDOW-WEB-TOUCH-CAPACITY。页面失焦后丢弃旧触点的尾部事件。键盘动作仍由 ActionMap 解析，触点分区语义归项目（见[原生项目练习](../../arp-native-sdk/SKILL.md)）。

InputActionMap 以字符串 ID 区分配置。bindButton 支持 key 和 gamepadButton；bindAxis1D 支持 axis1D、mouseDeltaX、mouseDeltaY、mouseWheel 和 gamepadAxis。检查每个结果，先 registerActionMap，再 bindPlayerActionMap。玩家槽和手柄槽不是同一身份，手柄槽显式写在绑定上。

## 场景里的角色和跟随对象

把 InputSystem 放在场景外，确保它活得比所有引用它的组件久。给角色先装 PlayerInputComponent，再装 CharacterControllerComponent；两者的 update 顺序影响本帧位移。CameraFollowComponent 在 late update 读取目标局部变换，跟随对象与目标应共享坐标系。只移动 Transform，不自动碰撞、渲染或修改镜头投影。移除输入组件或角色前先移除持有 playerInput 指针的控制器和跟随组件。

PlayerInputComponentDesc.actionMapId 非空时固定动作表身份，空串则读取该槽当前绑定的表。宿主可用 InputSystem::actionState(slot, expectedMap) 做相同检查。每帧 beginFrame 后调用 Scene::update，再检查 PlayerInputComponent::actionState().ok()。游戏表与菜单表即使存在同名动作也不能混用：

- InvalidBinding / INPUT-ACTION-MAP-MISMATCH：当前绑定与指定 ID 不同。切回游戏表，或在菜单期间停用游戏控制器并明确处理输入归属。不要直接读原始按键补偿。
- MissingActionMap：尚未给该槽绑定动作表，或缺少输入系统；InvalidPlayerSlot：检查玩家槽容量。

参见[原生 SDK](../../arp-native-sdk/SKILL.md) 的 component 练习 --drive right。用 pressed 发送一次标记事件；若改用 held，第二帧标记会跟着角色移动。

在帧边界调用 rebindAction(mapId, action, binding)。同名映射的所有玩家共享修改；独立偏好用不同 mapId。改变按钮与轴的类别、轴两键相同、设备槽越界或动作不存在均拒绝，之前的绑定保持不变。下一次 beginFrame 按物理状态重建，切换时已经按下的新键可以 held，但不合成新的 pressed。需要重启后保留键位时由项目保存并验证配置。

## 帧顺序

1. 主线程 pumpEvents，清空上次的批次，使用新 InputFrame，通过 applyWindowInputToInputFrame 转入同一窗口的有序事件。保留失焦、最小化和关闭屏障，避免在失焦后继续向该窗口投递手柄输入。
2. 对聚焦的窗口，按槽调用 platform::readGamepad(slot, sample)。检查 ok() 后用 InputEvent::gamepad(slot, sample)，填写 event.windowId 再添加到同一帧。断开也要提交空样本以释放按键；读取失败不能当作已断开。手柄事件是完整快照，没有事件时保留上次状态。左右摇杆区间为 [-1,1]，正 Y 向上；扳机为 [0,1]。引擎不猜测死区，按项目设备策略显式处理。
3. 对同一帧调用 ui::Runtime::dispatchFrame(frame, {windowId, maxEvents})，成功后将 eventConsumption 原序传给 InputSystem::beginFrame。未使用 UI 时调用单参数重载。UI 默认路由键鼠与文本，不自动将触点或手柄伪装为鼠标；项目为菜单明确调用对应事件的 consumePointer 或 consumeGamepad。只按下时消费的触点在释放前不会泄漏到玩法。按键释放会清除原先的持有状态。
4. 只在 beginFrame 成功后读取 actionState(playerSlot) 和 touches()。后者借用活动触点列表，以 contactId 追踪，不用数组下标；同帧短按的边沿从原始 Touch 事件及其消费结果读取。触点坐标为窗口客户区逻辑坐标，左上为原点。Begin、Move、End 或 Cancel 必须按身份配对。失焦清理全部活动触点及手柄状态。非法序列报 INPUT-TOUCH-SEQUENCE，超限和非法采样整帧拒绝，勿重复派发已经处理过的 UI 副作用。
5. 保留动作快照，在物理固定步读取轴值，通过 PhysicsWorld2D::setVelocity 和 step 推进。按下边沿只消费一次，不要在一个显示帧内每个物理子步重复触发。

## 平台边界

Windows 适配器采用 [XInput 状态](https://learn.microsoft.com/en-us/windows/win32/api/xinput/ns-xinput-xinput_gamepad) 与 [触点消息](https://learn.microsoft.com/en-us/windows/win32/inputmsg/wm-pointerdown)。隐藏窗口探测不创建 GPU 曲面。没有手柄或触屏时，仅可验收合成事件与探测流程。Web、Apple 和其他宿主需单独验证输入来源。
