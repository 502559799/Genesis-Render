# P4-2 动画状态机与动画编辑器

P4-2 在引擎既有骨骼动画、混合节点与 `AnimationStateMachine` 基础上，补齐了 2D BlendSpace、骨骼遮罩分层混合、状态内嵌混合子图、动画事件全链路、Scene 持久化与 `.animgraph.json` 复用资产，并在 Genesis Editor 内提供了可视化状态机画布、BlendSpace 交互面板与片段事件时间轴，同步打通 Lua、CLI、MCP 与 `.gpkg` 资源闭包。

## 新增引擎能力

1. **状态内嵌混合子图与画布布局持久化**：`AnimationState` 新增可选 `motion` 子节点（可嵌套 `BlendSpace1DNode`、`BlendSpace2DNode`、`Blend2Node`、`Add2Node`）和 `editor_pos`，保留单 `clip` 状态的 100% 兼容。典型结构如 `Locomotion` 状态内部挂载 `BlendSpace1D(Idle/Walk/Run)`，并与 `Wave` / `Death` 等动作状态平滑交叉淡化。
2. **2D BlendSpace (`BlendSpace2DNode`)**：按 `parameter_x` / `parameter_y` 参数驱动二维混合点集（安全反距离平方加权，命中采样点直接精确对齐），适合八方向移动与瞄准偏移，事件仅从最高权重分支收集以避免重复触发。
3. **骨骼遮罩与参数驱动分层 (`Blend2Node` / `Add2Node`)**：新增 `weight_parameter`、`filter_enabled` 与 `bone_mask`（关节节点索引列表），支持下半身跑动与上半身挥手/攻击分层叠加。
4. **参数统一同步与动画事件全链路**：`AnimationTree` 统一维护 float 参数、bool 参数、trigger 与 `clip_events` 叠加表；`StateMachineNode` 自动同步参数并消费已触发的 trigger；`ClipNode` / `BlendSpace1D` / `BlendSpace2D` / `StateMachine` 全路径收集 `AnimationEvent`，在 `AnimationPlayerComponent` 记录当帧 `fired_events` 与最近 16 条 `recent_event_log`。导入的 `.glb` 保持不可变，`clip_events` 仅克隆至实体私有 `AnimationLibrary`。
5. **Scene 序列化与 `.animgraph.json` 复用资产**：`scene_loader` 新增 `components.animation_tree` 读写，支持通过 `graph: "animations/*.animgraph.json"` 引用独立复用动画图并在场景中按需覆盖参数或初始状态；`resource_closure` 与 `PackageExporter` 自动将场景与 Lua 引用的 `.animgraph.json` 打入 `.gpkg`。

## Editor 可视化动画编辑器与验收步骤

启动 Editor 打开内置演示场景：

```bash
./build/bin/genesis_editor --backend metal --workspace 3d --assets assets --scene assets/scenes/animation_studio.scene.json
```

或在顶部菜单选择 `Scene -> Load Template: Animation State Machine Showcase (P4-2)`。

建议验收项目：

1. **可视化状态机画布（底部 `Animation Editor -> State Machine`）**：
   - 查看 `Hero_StateMachine` 的状态卡片（当前激活状态绿色高亮并带实时进度/淡化条、`[BS1D]` / `[Clip]` 类型标签、紫色 `* Any State` 节点）与带条件标签的曲线转换箭头。
   - 拖拽状态卡片调整布局、双击状态卡片立即 `Travel` 测试、点击 `+ State` / `+ Transition` / `Auto Layout` 编辑状态与条件，并用 `Cmd+Z` / `Cmd+Shift+Z` 验证撤销重做。
   - 在右侧 `Live Parameters & Triggers` 拖动 `speed`（0→1 混合 Idle/Walk/Run）、拖动 `upper_wave`（上半身骨骼遮罩挥手叠加）、点击 `Trigger: wave` 或勾选 `dead` 验证 `* -> Death` 及恢复。
2. **交互式 1D/2D BlendSpace 与骨骼遮罩（`BlendSpace & Layers` 标签）**：
   - 选中 `Hero_StateMachine` 切换目标节点，体验 1D 混合条实时拖拽以及 `Blend2 [Masked]` 的骨骼遮罩预设（`Upper Body` / `Lower Body` / `Arms Only`）和逐关节复选框。
   - 顶部下拉框切换为 `Hero_BlendSpace2D`，在 2D XY 交互面板中直接拖动绿色游标观察实时权重光环与角色姿态混合。
3. **片段与事件时间轴（`Clips & Events` 标签）**：
   - 选择 `Walk` / `Run` / `Wave` 片段查看金色事件图钉（`footstep`、`wave_peak`），拖动播放头并点击 `+ Event at Playhead` 新增或编辑事件，在底部 `Live Fired Events` 监控当帧触发日志。
4. **`.animgraph.json` 复用、Lua 互动与 `.gpkg` 导出**：
   - 点 `Save .animgraph.json` 导出动画图资产，在左侧 `FileSystem -> animations/` 双击或拖入 3D 视口应用到选中角色。
   - 切到顶部 `Game` 标签，拖动 `Locomotion Speed` / `Upper-Body Wave Mask` 滑块或点击 `Wave (W)` / `KO (K)` / `Sprint (R)` 按钮观察角色过渡与 `footstep`/`wave_peak` 触发的脚底粒子爆发，再执行 `Export .gpkg` 验证闭包打包。

## Lua、CLI 与 MCP 接口

- Lua 内置控制：`genesis.anim_play(target, clip[, fade_seconds])`、`genesis.anim_travel(target, state)`、`genesis.anim_state(target)`、`genesis.anim_set_float(target, name, value)`、`genesis.anim_get_float(target, name[, fallback])`、`genesis.anim_set_bool(target, name, value)`、`genesis.anim_trigger(target, name)`、`genesis.anim_event(target[, name])`、`genesis.anim_load_graph(target, path)`。
- 反射组件：`AnimationTree` 新增 `graph`、`initial_state`、`current_state`、`previous_state`、`transitioning`、`transition_weight` 与 `travel` / `start` / `setFloat` / `getFloat` / `setBool` / `getBool` / `trigger`；`AnimationPlayer` 新增 `last_event` 与 `hasEvent`。
- 对象级 MCP：`genesis_editor_inspect` / `genesis_editor_apply` 支持读写 `animation_tree.enabled`、`animation_tree.active`、`animation_tree.graph`、`animation_tree.initial_state`。
- CLI 与 Schema：`genesis_cli.py validate` 校验 `components.animation_tree.graph` 和 `animations/*.animgraph.json`；`genesis_get_scene_schema` 提供 `animation_tree`、`anim_graph_asset` 与 `anim_lua` 契约。

## 自动化回归与跨后端核验

```bash
./build/bin/genesis_tests --all-backends --filter animation
./build/bin/genesis_editor_tests
./build/bin/genesis_studio_tests
./build/bin/genesis_agent_tests
python3 -m unittest discover -s tools -p 'test_studio*.py'
python3 tools/test_stage3_mcp_and_templates.py
```

- 四后端动画运行时与 GPU 场景回归全通过（23/23 项测试，243 项检查，0 失败，0 日志错误，跨后端一致）。
- `genesis_editor_tests`（717 项检查，0 失败）：覆盖 `animation_tree` 组件注册（31 个描述符）、MCP 属性修改与撤销重做、`.animgraph.json` 读写与 `animation_studio.scene.json` 导出 `.gpkg` 闭包往返。
- `genesis_studio_tests`（191 项检查）、`genesis_agent_tests`、238 项 Python Studio 测试与 Stage 3 MCP 测试全部通过。
- 960×540 `animation_studio.scene.json` 四后端交互回放（点击 `anim_wave` / `anim_death` / `anim_run` 按钮，验证 `Locomotion -> Wave -> Death -> Locomotion` 与 `footstep`/`wave_peak` 事件）：Vulkan / Metal / WebGPU 之间 `mean_diff = 0.000/255`（`max = 0`），与 OpenGL `mean_diff = 0.002/255`。
