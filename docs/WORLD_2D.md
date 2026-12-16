# 2D 关卡编辑与验收

[Lantern Vale 示例场景](../assets/scenes/lantern_vale.scene.json)包含 3 层 TileMap、1 台 Camera2D 和 2 个 Physics2D 实体。[Lua 脚本](../assets/scripts/lantern_vale.lua)处理按键、跳跃时机、胜利、重开和 HUD。地形、物理、相机和角色绘制由引擎处理。

## 人工验收

从仓库根目录运行以下命令。示例在 macOS 使用 Metal。

```sh
build/bin/genesis_editor --backend metal --workspace game --scene assets/scenes/lantern_vale.scene.json
```

1. 在 Game 中用 A/D 或左右键移动，空格或上键跳跃。检查角色能穿过浮岛底部并落在顶部，沿地面向右能跳过四个缺口。掉落后自动重开。
2. 向右走到镜头跟随角色时，检查左上角 HUD 保持固定。碰到红旗显示 `TRAIL COMPLETE`，按 R 回到起点。
3. 切换到 2D，模拟暂停。选中 `Terrain`，在 Inspector 设 `Brush ID` 为 1，按住 Shift 和鼠标左键在缺口画一排地面。Alt / Option 加左键擦除。拖动途中按 Esc 取消，松开后每笔可以单独撤销、重做。回到 Game 按 R，检查角色可走过补好的缺口。
4. 选中 `Scout` 拖动中心或右下角手柄，检查出生位置和碰撞盒。选中 `Trail camera` 修改 Zoom 和 Offset，观察黄色 16:9 参考框。Game 和 Player 根据实际视口宽高比计算横向范围。保存场景时角色保留出生参数。
5. 通过 `Export .gpkg` 导出。重新导入 Editor 或用独立 Player 打开，检查贴图、脚本、相机限制和胜负循环。

```sh
build/bin/genesis_editor --headless --backend metal --workspace 2d \
  --scene assets/scenes/lantern_vale.scene.json --frames 1 --export-package /tmp/lantern_vale.gpkg
build/bin/genesis_player --backend metal --package /tmp/lantern_vale.gpkg
```

## 场景模型

在 Scene 的 `2D Canvas & HUD` 菜单创建节点，也可以在 Inspector 的 `2D & UI` 添加组件。建议每个世界层、物体或相机使用独立节点，便于在画布选中和调整。位置使用世界像素，原点在左上方，向右和向下为正。世界层在后处理后按 `z_index` 从小到大绘制，屏幕媒体与 HUD 叠加在其上。树级显隐影响绘制和相机选择，隐藏的碰撞体仍可阻挡或触发。

| 组件 | 行为与限制 |
|---|---|
| `components.tilemap` | `position` 为左上角，`columns`、`rows` 每边最大 2048，总格数不超过 1,048,576。`tile_size` 是正方形边长。`cells` 为行优先数组，空格为 0，图集 `atlas_columns × atlas_rows` 从 1 开始编号，编号上限 65535。无贴图时按 `tint` 填色。仅遍历视野或碰撞扫描范围内的格子。 |
| `components.camera2d` | 使用第一个活动且树中可见的相机。未指定时世界原点对应屏幕原点，比例 1:1。`follow` 按名称查找 Physics2D 中心，找不到时用 `center`，再加 `offset`。可见高度为 `view_height / zoom`。`bounded` 开启时限制在 `bounds_min`、`bounds_max` 内，小于视口的轴居中。`background` 可用透明色透出 3D。 |
| `components.physics2d` | `position` 为出生左上角，`size` 是碰撞盒及贴图尺寸。`velocity` 单位为像素/秒，`gravity` 为垂直加速度，`restitution` 为 0 到 1 的反弹比例。`dynamic=false` 固定位置，`sensor=true` 只检测重叠。 |

`solid=true` 的地图中非空格参与碰撞。`one_way_id` 可指定一种只阻挡向下落体的编号，0 关闭。示例用 3 表示浮岛。装饰层和远景使用 `solid=false`。

把 `genesis_generate_tilemap` 生成的 v1 文件从 FileSystem 拖到 TileMap 的 `Drop .tilemap.json to replace terrain`。导入会替换网格、格子尺寸和图集，可撤销，保留当前图层的位置、着色、顺序、显隐和实心开关。也可以把生成文件的 JSON 对象直接放入 `components.tilemap`。保存后写入引擎的内联格子数据。源文件中的 `objects` 标记由游戏逻辑自行处理。

## Lua 接口

实体参数使用 `genesis.entity_find(name)` 返回的 ID。地图格坐标从 0 开始。

| 调用 | 效果 |
|---|---|
| `genesis.body2d_state(id)` | 返回 x、y、vx、vy、grounded、wall、ceiling。 |
| `genesis.body2d_velocity(id, vx, vy)` | 设置运动速度。 |
| `genesis.body2d_teleport(id[, x, y])` | 重置速度和接触状态。省略坐标时回到出生位置。 |
| `genesis.body2d_overlap(a, b)` | 两个盒子当前是否重叠，边缘相接不算。 |
| `genesis.tile2d(id, x, y[, tile])` | 读取编号，越界返回 0。提供编号时直接修改地图并返回是否成功，0 可擦除。保存场景会包含这些修改。 |
| `genesis.screen_to_world2d(x, y)` | 将逻辑视口像素反投影为世界坐标。 |

物理以 120 Hz 固定步长执行，单帧最多累计 0.1 秒。按 X、Y 顺序扫掠轴对齐矩形，适合平台跳跃和街机游戏。出生位置应避免实体相互穿插。触发器只查询当前位置。动态物体按顺序求解，物体之间逐对检测，大量静态地形建议用 TileMap。当前没有旋转刚体、多边形、关节和质量冲量求解。

## 自动验证

```sh
build/bin/genesis_tests --all-backends --filter world_2d
build/bin/genesis_editor_tests
```

[测试](../tests/test_world_2d.cpp)覆盖网格裁剪、生成地图导入、相机投影、固定步进、高速碰撞、单向平台、触发器、非法场景预检、Lua 和按键通关。非法输入用例会主动产生每后端 6 条拒绝日志。示例提供 `__GENESIS_PLAYTEST__.snapshot()`，独立 Player 可通过 `--playtest-ipc` 的 `inspect` 读取 `state`、`x`、`y` 和 `grounded`。
