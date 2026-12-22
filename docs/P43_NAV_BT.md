# P4-3 导航与行为树（Navigation & Behavior Tree）

P4-3 为引擎新增了零外部依赖、跨四后端（OpenGL / Vulkan / Metal / WebGPU）一致的 2.5D 导航网格、动态障碍物实时挖洞、带局部避障与骨骼动画联动的寻路代理，以及带类型化黑板的层次化行为树和 Editor 可视化编辑器，并打通 Scene 持久化、Lua、CLI、MCP 与 `.gpkg` 资源闭包。

## 新增引擎能力

1. **2.5D 导航网格与动态挖洞（`NavMesh` / `NavMeshVolumeComponent` / `NavObstacleComponent`）**：
   - 从场景静态网格（支持平面、斜坡、台阶与非轴对齐障碍墙）自动体素化高度场，按 `max_slope_degrees`、`max_step_height` 与 `agent_radius` 进行可行走区域提取与边缘膨胀。
   - `NavObstacleComponent` 支持 `Box` 与 `Cylinder` 两种形态，运行时移动或开关 `carve` 自动触发增量重挖洞（`area_cost <= 0` 阻挡，`> 1` 变为减速/惩罚区）并通知受影响 Agent 自动重寻路。
   - 内置 8 邻域防切角 A* 寻路、不可达目标的部分路径回退（`Partial`）、视距拉直平滑（LOS String-Pulling）与 `.navmesh.json` 持久化。
2. **寻路代理与群体局部避障（`NavAgentComponent` / `NavigationSystem`，order 80）**：
   - 支持加速度、角速度平滑转向、到达判定（`stopping_distance`）、定时/动态障碍触发重寻路与相互排斥+侧向偏置局部避障（多 Agent 迎面错身不卡死、不穿墙）。
   - `sync_animation_speed` 开启时自动将归一化速度写入同实体的 `AnimationTree` `speed` 参数，驱动 `Idle -> Walk -> Run` 平滑混合。
   - 支持四后端 3D 调试线绘制（青色 NavMesh 边界、橙红色动态障碍挖洞框、绿色 A* 路径与金色目标十字）。
3. **行为树与类型化黑板（`BehaviorTree` / `Blackboard` / `BehaviorTreeSystem`，order 75）**：
   - `Blackboard` 支持 `bool`、`int`、`float`、`Vec3`、`string` 键值存储与序列化。
   - 内置完整节点库：组合节点（`Sequence`、`Selector` 支持高优先级分支抢占、`Parallel`）、装饰节点（`Inverter`、`Repeater`、`Cooldown`、`Timeout`、`Succeeder`）、条件节点（`BBCheck`、`CheckTargetInRange`、`CheckArrived`）、动作节点（`Wait`、`MoveTo`、`Patrol`、`SetBB`、`AnimTrigger`、`AnimSetFloat`、`AnimSetBool`、`LuaCallback`）。
   - 支持可复用 `ai/*.bt.json`（`version: 1`，`kind: "Genesis.BehaviorTree"`）资产加载、保存与 `.gpkg` 闭包打包。

## Editor 可视化编辑器与验收步骤

启动 Editor 打开内置演示场景：

```bash
./build/bin/genesis_editor --backend metal --workspace 3d --assets assets --scene assets/scenes/navigation_bt_studio.scene.json
```

或在顶部菜单选择 `Scene -> Load Template: Navigation & Behavior Tree Showcase (P4-3)`。

建议验收项目：

1. **3D 视口实时导航叠加**：观察迷宫地面青色 NavMesh 边界、橙色 `DynamicGate` 挖洞线框、3 个带骨骼动画的人偶（`Guard_Alpha`、`Guard_Beta`、`Chaser_Gamma`）以及实时延伸的绿色 A* 绕障路径与金色目标标记。
2. **底部 `AI & Nav Editor -> Behavior Tree` 画布**：
   - 观察树节点实时运行高亮（青色=`Running`、翠绿=`Success`、珊瑚红=`Failure`），可拖拽节点、点击 `Auto Layout` / `Fit View`、`+ Child` 增删节点（接入 `Cmd+Z` / `Cmd+Shift+Z` 撤销重做），右侧 `Live Blackboard` 可实时观察与修改黑板变量（如 `alert`、`patrol_index`）。
   - 顶部下拉框切换 `Guard_Alpha` / `Guard_Beta` / `Chaser_Gamma` 查看不同行为树结构，点击 `Save .bt.json` 保存资产并可在左侧 `FileSystem -> ai/` 双击应用。
3. **`Navigation & NavMesh` 标签页**：调整 `Cell Size` / `Agent Radius` 并点击 `Re-Bake Now`，勾选/取消 `DynamicGate [Carve]` 观察障碍实时挖洞和 Agent 绕路/抄近道，也可手动指定目标点点 `Go` / `Stop`。
4. **切到 `Game` 标签互动**：点击 `Gate (G)` 开关动态门、点击 `Beacon (B)` 切换信标位置、点击 `Mesh (N)` 开关 NavMesh 线框，观察追击者与守卫动态绕障、迎面避障与到达后触发 `Wave` 挥手，并执行 `Export .gpkg` 验证独立打包。

## Lua、CLI 与 MCP 接口

- Lua 导航接口：`genesis.nav_bake()`、`genesis.nav_set_target(target, x, y, z | goal_entity)`、`genesis.nav_stop(target)`、`genesis.nav_find_path(sx,sy,sz, gx,gy,gz)`、`genesis.nav_status(target)`、`genesis.nav_remaining(target)`。
- Lua 行为树接口：`genesis.bt_load(target, path)`、`genesis.bt_set(target, key, val)`、`genesis.bt_get(target, key)`、`genesis.bt_status(target)`、`genesis.bt_reset(target)`。
- 反射组件与对象级 MCP：`NavMesh`、`NavObstacle`、`NavAgent`、`BehaviorTree` 已接入反射与 `genesis_editor_inspect` / `genesis_editor_apply`（`nav_mesh.*`、`nav_obstacle.*`、`nav_agent.*`、`behavior_tree.*`）。
- CLI 与 Schema：`genesis_cli.py validate` 校验 `components.behavior_tree.tree` 与 `ai/*.bt.json`；`genesis_get_scene_schema` 提供 4 个新组件与 `bt_asset` / `nav_bt_lua` 契约（compact 保持在 `6012 / 6144` 字节以内）。

## 自动化回归与跨后端核验

```bash
./build/bin/genesis_tests --all-backends --filter navigation
./build/bin/genesis_editor_tests
./build/bin/genesis_studio_tests
./build/bin/genesis_agent_tests
python3 -m unittest discover -s tools -p 'test_studio*.py'
python3 tools/test_stage3_mcp_and_templates.py
```

- 四后端导航与行为树回归全通过（7/7 项测试，93 项检查，0 失败，0 日志错误，跨后端一致）。
- `genesis_editor_tests`（770 项检查，0 失败）：覆盖 35 个组件描述符、`nav_agent`/`nav_obstacle`/`behavior_tree` MCP 编辑与撤销重做、`.bt.json` 读写及 `navigation_bt_studio.scene.json` 导出 `.gpkg` 闭包往返。
- `genesis_studio_tests`（191 项）、`genesis_agent_tests`、242 项 Python Studio 测试（含 `test_studio_nav_bt.py`）和 Stage 3 MCP 测试全部通过。
- 960×540 `navigation_bt_studio.scene.json` 四后端交互回放（点击 `Gate (G)` 开启居中动态障碍门 + 点击 `Beacon (B)` 切换信标）：Vulkan / Metal / WebGPU 之间 `mean_diff = 0.000/255`（`max = 0`），与 OpenGL `mean_diff = 0.000/255`。
