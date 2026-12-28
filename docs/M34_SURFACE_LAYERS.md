# M3-4 材质特效层与可视化编辑

**Surface FX Layer** 在原网格的颜色绘制中叠加特效。用它让金属武器逐渐消失、给布料加灼烧边缘，或让角色受击时亮起轮廓。单独的护盾和热浪仍可使用 [M3-3 Surface FX](M33_SURFACE_FX.md)。需要独立运动的火星、烟雾或碎片时，可把[粒子](M32_PARTICLE_SURFACES.md)放在同一条 VFX 时间轴上预览。

## 在 Editor 中验收

从仓库根目录运行以下命令，也可以直接打开 [surface_layers_lab.scene.json](../assets/scenes/surface_layers_lab.scene.json)。

```sh
build/bin/genesis_editor --scene "$PWD/assets/scenes/surface_layers_lab.scene.json" --workspace 3d --backend metal
```

上排是原始材质，下排使用相同的基础参数和独立的材质实例。场景不需要脚本。点击底部 **VFX Timeline** 左边的轨道名选中对象，在右侧 **MeshInstance3D** 中找到 **Surface FX Layer**。先暂停，再取消勾选、重新勾选，观察下排的变化。

| 轨道 | 看哪里 | 建议操作 |
| --- | --- | --- |
| Cobalt FX / Dissolve | 蓝色金属上的高光保留，孔洞沿青色边缘移动 | 暂停并在轨道上拖到 1.68 秒，此时强度曲线到达峰值。将 Dissolve 拉到 1，球应完全消失。再撤销 |
| Velvet FX / Burn | 紫色布料的柔和反光仍可见，溶解截面带有橙色亮边 | 改 Edge Width 和 Edge Color。将 Flow Speed 设为 0，噪声停止移动 |
| Amber FX / Rim pulse | 橙色次表面材质的球心保留原色，边缘亮度随时间起伏 | 在 0、0.66、2 秒之间切换。亮边应先增强再恢复。提高 Fresnel Power，亮边变窄 |

1. **Burn / Pulse / Warp / Fade** 会替换当前特效设置，依次生成灼烧、脉冲轮廓光、背景扭曲和交界淡化。Warp 需要背景细节，Fade 需要与不透明几何相交。建议在 [M3-3 的网格和相交球场景](../assets/scenes/surface_fx_lab.scene.json)上试后两项。
2. **Strength Curve** 控制溶解阈值、菲涅耳强度和扭曲幅度的共同倍率。双击空白处增加关键帧，拖动圆点调整时间和值，右键删除。**Clear Keys** 恢复恒定强度。**Repeat** 控制单条曲线，时间轴的 **Loop** 控制整个预览区间。单次曲线若超出预览时长，请调长时间轴或关掉全局循环。
3. **Copy FX / Paste FX** 可以在同一 Editor 会话中跨材质复用参数和曲线，保留目标的着色模型、贴图及开关。**Reset FX** 清空效果。共享材质的所有对象会一起更新，单独调整前可点 **Make Unique**。保留导入模型原始材质时，先检查 **Override all slots** 的影响，它会把首个材质的副本应用到所有槽。
4. **VFX Timeline** 支持播放、暂停、单步、重开和拖动。轨道纵轴显示当前强度倍率，恒定倍率的轨道也可以有流动噪声。没有粒子或拖尾时，拖动可直接求值。存在粒子或拖尾时沿用固定步长重放。材质预览不改写场景参数或全局着色器时间。脚本游戏在 Game 工作区使用运行时钟，编辑特效请切到 3D。
5. 保存场景副本再打开，确认曲线和基础材质都保留。独立 **Surface FX** 也能使用预设和曲线。它一直使用透明无光照路径，切回普通材质后由 **Surface FX Layer** 开关决定是否叠加。

## 场景配置与 Lua

```json
{
  "name": "Pulse",
  "shading": "cloth",
  "base_color": [0.29, 0.041, 0.22, 1],
  "sheen": 1,
  "fx_layer": true,
  "fresnel": 3,
  "edge_color": [0.1, 0.85, 1],
  "fx_strength": 0.8,
  "fx_duration": 2,
  "fx_loop": true,
  "fx_curve": [[0, 0], [0.3, 1], [1, 0]]
}
```

- `fx_layer` 默认关闭。没有有效效果时继续走原材质路径。开关关闭时仍保存已编辑的参数。旧场景没有这些字段时保持原有行为。
- `fx_strength` 默认 1，范围 0 到 1。`fx_duration` 默认 1 秒，范围 0.01 到 30 秒。`fx_loop` 默认关闭，播放结束后保持最后一个值。运行时从场景加载开始计时，切换开关不会重新计时。
- `fx_curve` 最多 16 组归一化的时间和值。载入时按时间排序，重复时间保留后写入的值。相邻点线性插值，两端保持端点值，空曲线为 1。关键帧作用于强度，Depth Fade 保持世界距离，Flow Speed 仍以每秒噪声格数计。
- Lua 可读写开关、倍率、时长、循环和[原有九项特效参数](M33_SURFACE_FX.md)。关键帧由 Editor 或场景 JSON 配置。要用游戏事件直接控制溶解进度，可以清空曲线，再让脚本控制 `dissolve`。

```lua
local m = renderer:findMaterial("Velvet FX")
m.fx_layer = true
m.fx_strength = 1
m.flow_speed = 0
m.dissolve = 0.5
```

## 渲染边界和性能

| 组合 | 实际路径 |
| --- | --- |
| Renderer Default、Cook-Torrance、Blinn-Phong、Unlit、Subsurface、Cloth | 先执行原模型着色，再应用特效。保留原有高级 PBR 和 Material Graph 的适用范围。节点单独预览会暂时跳过特效 |
| 溶解、轮廓光 | 保留原混合和深度策略。原本参与方向光级联投影的不透明物体，在投影和颜色绘制中使用相同局部坐标、时钟和溶解阈值。原有阴影通道对贴图 Alpha Mask 的限制仍在 |
| 扭曲、深度淡化 | 进入透明队列，关闭深度写入。扭曲与透射复用同一份背景，深度淡化与软粒子复用可采样深度。缺少必要输入时按 M3-3 的方式回退 |
| 完全溶解 | 以采样后的阈值为准。达到 1 后跳过颜色和投影，不为这个网格请求背景拷贝 |
| 批量网格 | 有效叠加层使用扩展材质布局和普通网格绘制，当前不走 GPU Driven 或 Meshlet 合批。大批同材质对象需按场景实测。关闭开关可恢复原路径 |

现有 `surface_fx_draws` 包含独立和叠加两种形式。`surface_layer_draws` 统计其中使用叠加层的颜色绘制。`surface_layer_shadow_draws` 统计使用溶解着色器的投影次数，按级联分别计数。指标可从 Player 的 quality 结果和移动端 profile 日志查看。

在 Apple M4 Max 上用桌面 Player 运行本场景，960 × 540，固定步长 1/60 秒，关闭阴影。仅切换下排三个材质的 `fx_layer`。每种配置预热 60 帧、记录 180 帧，交替顺序重复三轮。下表为 540 个 GPU 样本的中位数和 P95，单位 ms。

| 后端 | 关闭时中位数 | 开启时中位数 | 关闭时 P95 | 开启时 P95 |
| --- | ---: | ---: | ---: | ---: |
| Metal | 0.1534 | 0.1943 | 0.2258 | 0.2981 |
| Vulkan | 0.1731 | 0.2062 | 0.2722 | 0.3165 |
| WebGPU | 0.1337 | 0.1554 | 0.1837 | 0.2126 |

两组均为 9 次绘制，背景拷贝和深度采样通道均为 0。这里测的是三件不透明物体的溶解或轮廓光。扭曲、淡化、开启阴影、大面积覆盖和移动真机要另测。

## 验证记录

- [专项测试](../tests/test_m34_surface_layers.cpp) 覆盖参数兼容、Lua、曲线、重播、模型还原、Material Graph、深度和透射共享、Forward 和 FrameGraph 地面投影。四后端 13 个用例、562 项检查通过。固定第 60 帧对照 Metal，Vulkan 和 WebGPU 的 RGB 一致，OpenGL 最大差值为 1/255。
- [编辑控件测试](../editor/tests/test_material_graph.cpp) 覆盖预设、关键帧、跨材质复制和撤销重做。[Editor 核心测试](../editor/tests/test_editor_core_and_package.cpp) 覆盖快照、序列化、时间轴与包，900 项检查通过。
- 相同组件场景包已在 Editor、Chrome WebGPU、iOS 18.1 模拟器 Metal 和 Android API 35 模拟器 Vulkan 实际打开并检查画面。三个叠加层均提交，回退计数为 0。iOS 设备目标已编译，本轮未安装到实体手机。
- 全库 65 个着色器通过 GLSL、SPIR-V、MSL 构建。相关 22 个着色器另通过 WGSL 构建。新增和重构的 7 个着色器共 28 份输出与引擎内嵌版本逐项核对。全库 WGSL 重建时，本机 Naga WASI 无法转换既有 `anim/skinning.comp` 的 `isinf`，该模块保留仓库原有烘焙产物。

实现入口包括 [材质与队列](../src/genesis/renderer/material.hpp)、[绘制和投影](../src/genesis/renderer/render_system_frame.cpp)、[共享表面效果](../src/genesis/renderer/shaders/common/surface_effect.h)、[曲线编辑](../editor/ui/vfx_editor_widgets.cpp) 和 [VFX Timeline](../editor/ui/bottom_panels.cpp)。
