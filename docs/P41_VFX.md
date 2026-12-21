# P4-1 粒子系统与可视化特效编辑器

P4-1 在原有确定性 CPU 粒子系统基础上补齐了面向实际游戏开发的 3D 特效、拖尾、子发射器、多层复用资产与 Editor 交互式编辑能力，并同步接入 Lua、CLI、MCP 与 AI Game Studio。全部渲染沿用 `ui/batch` 透明批处理管线，OpenGL、Vulkan、Metal 和 WebGPU 保持像素一致。

## 新增引擎能力

1. **渲染形态与序列帧翻页**：`ParticleEmitterComponent` 新增 `render_mode`（`Billboard` 相机公告板、`StretchedBillboard` 速度拉伸、`HorizontalBillboard` 地面冲击波、`VerticalBillboard` 垂直立柱），以及 `sheet_columns` / `sheet_rows` / `sheet_fps` / `sheet_random_start` 翻页动画。
2. **内置程序化特效贴图**：`RenderSystem` 初始化时生成 5 张 64×64 无外部依赖的程序化贴图（`builtin:soft`、`builtin:spark`、`builtin:ring`、`builtin:smoke`、`builtin:star`），支持直接拖入工程 PNG 替换。
3. **生命周期、力场与曲线**：新增 `start_delay`、`duration`、`looping`、`radial_acceleration`、`vortex_strength`、`start_rotation_min/max` 与 `velocity_curve`（速度随生命周期变化），保留既有 `version: 1` 场景完全兼容。
4. **子发射器**：支持 `OnBirth`、`OnCollision`、`OnDeath` 三类触发事件、目标实体选择、触发概率和速度继承，带递归深度（上限 2）和单步生成上限保护。
5. **两类 3D 拖尾**：
   - 实体丝带拖尾 `TrailRendererComponent`（场景键 `trail_renderer`，Lua 类型 `TrailRenderer`），支持 `View` / `WorldUp` / `LocalY` 对齐、`Stretch` / `Tile` UV 模式、宽度曲线与颜色渐变，适合武器刀光、投射物与技能轨迹。
   - 粒子自带拖尾（`trail_enabled`、`trail_segments`、`trail_lifetime`、`trail_width_scale`），采用按容量预分配的平铺缓冲，稳态更新无逐粒子堆分配。
6. **10 套单层预设与 `.vfx.json` 多层复用资产**：在原有 6 套预设外新增 `Explosion`、`Trail`、`SkillNova`、`HitImpact`；支持将单层或多层父子特效树导出为 `vfx/*.vfx.json`（`vfx_version: 1`），多实例加载时自动重映射内部子发射器目标名，避免跨实例冲突。

## Editor 可视化编辑与验收步骤

启动 Editor 打开内置演示场景或模板：

```bash
./build/bin/genesis_editor --backend metal --workspace 3d --assets assets --scene assets/scenes/vfx_studio.scene.json
```

或在顶部菜单选择 `Scene -> Load Template: VFX Studio Showcase (P4-1)`。

建议验收项目：

1. **3D 实时预览与 4 组特效**：在 `3D` 工作区直接观察左至右 4 组效果（爆炸拉伸火花 + 地面冲击波 + 死亡烟雾子发射器、火焰 + 烟雾、技能地面环 + 涡流星光粒子拖尾、绕轨彗星 `TrailRenderer3D` 丝带）。
2. **交互式渐变与 2D 曲线**：选中 `VFX_Explosion` 或 `VFX_CometTrail`，在右侧 `Inspector` 直接拖拽棋盘格透明渐变条上的色标、拖拽 2D `Size Curve` / `Velocity Curve` / `Trail Width Curve` 关键帧（双击新增、右键删除），并用 `Cmd+Z` / `Cmd+Shift+Z` 验证撤销与重做。
3. **时间轴与爆发标记**：在底部 `VFX Timeline` 查看各粒子与拖尾轨道、`[Sub]` / `[Trl]` 标记和金色爆发菱形，使用 `Pause`、`Restart`、`+1/60s`、`Burst All`、`+ VFX Combo` 和 `Scrub` 滑块逐帧定位。
4. **`.vfx.json` 复用与 `.gpkg` 导出**：选中 `VFX_Explosion` 点 `Save .vfx.json`，在左侧 `FileSystem -> vfx/` 双击或拖入 3D 视口生成新实例，再切到 `Game` 标签点顶部 `Trigger Blast` / `Spawn Impact` / `Clear Trail` 验证 Lua 互动，并执行 `Export .gpkg` 导出独立运行包。

## Lua、CLI 与 MCP 接口

- Lua 内置控制：`genesis.spawn_vfx(path[, parent[, name[, x, y, z]]])`、`genesis.vfx_play(target)`、`genesis.vfx_stop(target)`、`genesis.vfx_restart(target)`、`genesis.vfx_burst(target[, count])`、`genesis.vfx_finished(target)`、`genesis.vfx_preset(target, preset)`、`genesis.vfx_clear_trail(target)`。
- 反射组件：`Particles` 与 `TrailRenderer` 暴露完整属性和只读统计。
- 对象级 MCP：`genesis_editor_inspect` / `genesis_editor_apply` 支持直接读取与修改 `particles.*` 和 `trail_renderer.*` 属性。
- CLI 与 Schema：`genesis_cli.py validate` 校验 `particle_emitter` / `trail_renderer` 贴图和 `vfx/*.vfx.json` 依赖；`genesis_get_scene_schema` 提供 `trail_renderer`、`vfx_asset` 与 `vfx_lua` 说明。

## 自动化回归与性能数据

```bash
./build/bin/genesis_tests --all-backends --filter particles
./build/bin/genesis_editor_tests
./build/bin/genesis_studio_tests
./build/bin/genesis_agent_tests
python3 -m unittest discover -s tools -p 'test_studio*.py'
```

- 四后端粒子、拖尾、子发射器与 10,000 粒子压测全部通过（28/28 项测试，277 项检查，0 失败，跨后端一致）。
- Apple M4 Max 实测：10,000 粒子含涡流/湍流/曲线 CPU 模拟约 `0.44 ms/step`；四后端 GPU 渲染 10,000 粒子加拖尾约 `1.21 ms`（Metal）、`1.27 ms`（Vulkan）、`1.63 ms`（WebGPU）、`1.81 ms`（OpenGL）。
- 960×540 `vfx_studio.scene.json` 四后端画面对比：Metal / Vulkan / WebGPU 之间 `mean_diff = 0.0000/255`（`worst = 0`），与 OpenGL `worst = 1`。
