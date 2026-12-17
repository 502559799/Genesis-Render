# P2-2 Highland 地形、植被和 Jolt 验收

在仓库根目录启动 [Highland 场景](../assets/scenes/p22_highland.scene.json)。在 Game 工作区操作画面里的按钮。

```sh
build/bin/genesis_editor --backend metal --workspace game --scene assets/scenes/p22_highland.scene.json
```

## 观察方法

| 操作 | 预期 |
|---|---|
| 等待 Pending 归零 | 默认半径 2，中心周围有 5 × 5 共 25 块地形。左上角显示 JOLT。三颗球落下后会弹跳、沿斜坡滚动，可能滚出视野。 |
| 点 East，再点 West | 每次相机沿 X 移动 16 个世界单位，Tile 横坐标增减 1。半径 2 时窗口换入一列 5 块、换出一列 5 块。返回后山坡形状和树的位置应一致。 |
| 连点 East，随后点 Drop balls | 相机移开时球留在原处。重新投放会将三球移到当前相机前方上空，清空速度并唤醒。观察弹跳、落地及阴影。 |
| 点 Trees ON，再点 Trees OFF | 按钮文字表示当前状态。关掉后树木及对应阴影消失，trees 变为 0，地形和球的碰撞保持。打开后原位置恢复。 |
| 点 Radius 2，再点 Radius 3 | 半径从 2 切到 3 后逐步补齐 7 × 7 共 49 块，切回后恢复 25 块。调低生成预算可看清 Pending 下降过程。 |

Loaded 和 Evicted 是累计生成和释放的地块数。正在承载非静态刚体的地块即使移出窗口也会保留，直到刚体离开。此时 colliders 可能大于 tiles，实际释放数也可能小于换出数。

## 创建和配置

在 Create Node → 3D Spatial & Primitives 选择 Terrain3D，或在现有 3D 节点上用 Add Component → Rendering 添加。示例中选 **Highland** 节点即可在 Inspector 修改参数、撤销和重做。地形支持平移，网格轴向和单元尺寸固定。流送中心取首个激活的游戏相机，没有相机时取世界原点。移动 Editor 自由观察相机不会移动游戏相机。

场景顶层可写 `"physics": { "backend": "jolt" }`。旧场景省略后端时默认使用 builtin。只要有启用且开启碰撞的 Terrain3D，整个物理世界会使用 Jolt，即使配置为 builtin。关闭全部地形碰撞后按场景配置选择后端。示例显式选择了 Jolt，关闭碰撞后球会穿过地表，恢复后可重新投放。

在场景或 Prefab 的实体 `components` 中使用下列配置。这里只保存参数，载入时重建网格和碰撞体。

```json
{
  "terrain3d": {
    "enabled": true,
    "seed": 83,
    "radius": 2,
    "budget": 5,
    "density": 13,
    "amplitude": 3.6,
    "vegetation": true,
    "collision": true
  }
}
```

| 参数 | 范围 | 作用 |
|---|---|---|
| seed | 整数 0–1000000 | 控制地形与树木分布，修改后重新生成 |
| amplitude | 0–16 | 起伏幅度，设为 0 得到平地 |
| radius | 整数 1–4 | 方形窗口半径，最多 81 个可见窗口地块 |
| budget | 整数 1–12 | 每次更新按从近到远的顺序补充的视觉地块上限 |
| density | 整数 0–64 | 每块最多 64 个植被候选点，按随机排序阈值和坡度筛选，实际棵数有变化 |

Lua 可用 `world:find("Highland").Terrain3D` 读写参数，例如 `t.vegetation = false`。Editor 属性路径使用 `terrain3d.density` 等。参见 [示例脚本](../assets/scripts/p22_highland.lua) 的 `__GENESIS_PLAYTEST__.snapshot()`，可读到后端、地形碰撞体数、中心坐标、窗口地块、植被和流送计数。

## 实现和性能边界

- 每块 16 × 16 个单元。按世界网格坐标在 CPU 同步生成高度和边缘法线，渲染和 Jolt 三角网格使用相同顶点，树根按所在三角面插值。当前支持程序化分块生成和卸载，外部高度图、磁盘异步读取不在本项范围内。
- 开启碰撞后，非静态、非触发刚体周围的地块优先生成，独立于视觉预算。窗口外仅保留其 CPU 数据和碰撞。分散的大量刚体会额外占用内存和生成时间，budget 无法限制这部分开销。
- 地形复用索引缓冲，离开窗口的顶点缓冲按在途帧延迟释放。树木复用网格，按地块做视锥剔除，距离超过 26 个世界单位时简化树冠。植被仅参与渲染和阴影，无独立树干碰撞。改变密度不重建地形。
- [Jolt Physics 5.3.0](https://github.com/jrouwe/JoltPhysics/releases/tag/v5.3.0) 源码和 [MIT 许可](../src/external/JoltPhysics/LICENSE) 随仓库提供，构建无需联网下载 Jolt。桌面和 Web 均使用单线程物理作业。Jolt 处理刚体、地形碰撞、冲量及射线和扫球查询。现有铰链和球关节仍由引擎原有约束求解器处理。
- Editor 的 `--rhi-report` 输出中，`frame.physics` 记录实际后端、刚体数和地形碰撞体数。`frame.terrain.uploads` 统计当帧上传的地块数。HUD 的 trees 统计整个窗口，报告中的 trees 统计地块剔除后进入绘制阶段的树，far_trees 是其中的远景子集。Metal 默认视角一次稳定帧实测为 25 块、3 个刚体、25 个地形碰撞体、153 棵候选树（113 棵远景）、0 块重新上传。该数据仅用于核对计数含义。

## 回归和打包

```sh
build/bin/genesis_tests --no-gpu
build/bin/genesis_editor_tests
for backend in metal vulkan opengl webgpu; do
  GENESIS_VALIDATION=1 build/bin/genesis_tests --backend "$backend" --filter p22_highland || exit 1
done
build/bin/genesis_editor --backend metal --headless --scene assets/scenes/p22_highland.scene.json --export-package /tmp/Highland.gpkg
build/bin/genesis_player --backend metal --package /tmp/Highland.gpkg
```

[专项测试](../tests/test_p22_highland.cpp) 覆盖连续换块、负坐标接缝、确定性回访、碰撞与查询、暂停单步、按钮点击、画面回读和场景重载。可设置 `GENESIS_P22_CAPTURE_DIR` 指向已有目录保存后端截图。

### 浏览器复验

桌面 WebGPU 默认使用 SPIR-V。浏览器使用内置 WGSL，需要独立验证。先配置 Emscripten 环境和 build-web 构建目录，再使用上面导出的包。

```sh
cmake --build build-web --target GenesisWebPlayer -j 8
python3 tools/genesis_cli.py export-web /tmp/Highland.gpkg -o /tmp/highland_web --runtime-dir build-web/bin
python3 -m http.server 8080 --bind 127.0.0.1 --directory /tmp/highland_web
```

在支持 WebGPU 的 Chrome 打开 `http://127.0.0.1:8080/`。本机已验证启动、开关植被、东西移动、扩大半径及重新投球。默认位置 25 块、326 棵树，关闭后 0 棵，恢复后向东移动一格并扩大半径为 49 块、621 棵树。检查树干、树冠及对应阴影，确认没有仅显示阴影的情况。

检查控制台中 `window.__genesisPlayer.frames` 持续增长且 `scriptErrorCount` 为 0，同时检查 GPU 日志。Lua 正常运行时，绘制管线仍有可能创建失败。共享 PBR 片元着色器只依赖场景和材质绑定，组 2 留给直绘、实例及 Meshlet 各自的顶点数据。[绑定回归测试](../tests/test_p15_gpu_driven.cpp) 也检查了这一约束。
