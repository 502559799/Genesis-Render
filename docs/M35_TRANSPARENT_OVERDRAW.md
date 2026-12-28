# M3-5 透明物体过度绘制分析与优化

M3-5 为渲染器和 Editor 提供透明物体过度绘制的实时分析与分层优化。你可以直接在 3D 视口或 Game 预览中开启逐像素 GPU 过绘热力图、在底部 **Debugger** 查看按实体排行的过绘贡献表，并按需组合批次合并、紧致公告板裁剪、近零 Alpha 与被遮挡软粒子丢弃、半分辨率双边上采样、前向透射率遮挡剔除和层数预算。

## 在 Editor 中验收

从仓库根目录启动 Editor 打开 [overdraw_lab.scene.json](../assets/scenes/overdraw_lab.scene.json)，也可以导入打包后的 `OverdrawFX.gpkg`。

```sh
build/bin/genesis_editor --scene "$PWD/assets/scenes/overdraw_lab.scene.json" --workspace 3d --backend metal
```

场景完全由组件搭建，包含三列透明对照区域：左侧 `DENSE SMOKE` 在不透明遮挡柱后叠加多层 CPU 软烟雾；中间 `SPARKS & GPU` 混合两组 CPU 加法火星/星芒和一组 GPU 计算环；右侧 `GLASS & FX` 叠放透射玻璃球与溶解护盾。

1. 点击底部 **Debugger** 面板，或在顶部菜单选择 **View -> Transparent Overdraw Heatmap**，勾选 **Heatmap**。视口左上角会出现热力图图例（`0.25x` 深蓝到 `12x+` 品红/白），背景不透明场景自动压暗为灰度以便辨认几何遮挡。
2. 在 Debugger 中关闭再开启 **Coalesce**，观察底部状态栏的 `Draws` 从一百余次合并为十余次，正常画面保持一致。
3. 在热力图下关闭再开启 **Tight** 与 **Alpha Trim**，观察烟雾与火星外圈锯齿状的透明方角消失，GPU 环的中心空洞恢复透明。切回正常画面验证外观无损。
4. 将 **Particle Res** 从 **Full (1x)** 切到 **Half (1/2x)**，热力图里中间与左侧粒子区域大幅降温，右侧玻璃与护盾保持全分辨率清晰。关闭热力图，观察左侧遮挡柱边缘与烟雾交界仍清晰无溢色。
5. 开启 **Transmittance Cull**，在 Debugger 或 **Pipeline -> Transparent Overdraw & Optimization** 中检查 `Culled` 与 `Fill` 下降。点击贡献表中的任意实体行，可直接选中对应节点进入 Inspector 调整。
6. 尝试 **Mobile Preset** 和 **Reset**，保存场景副本再重新打开，确认各项参数和旧场景兼容。

## 分析能力与统计指标

- **GPU 硬件过绘热力图**（`transparent_overdraw_view`）：在完成不透明场景后保留深度缓冲，将不透明场景亮度暂存到颜色附件 Alpha 通道，再用加法计数片元着色器渲染所有透明网格、Surface FX、CPU/GPU 粒子、拖尾与世界精灵。计数严格经过深度测试、溶解丢弃和 Alpha 裁剪，半分辨率粒子按 `0.25x` 实际着色成本累加。
- **零回读屏幕网格分析**（`ScreenOverdrawAnalyzer`）：每帧在 CPU 侧用 `64 x 36` 屏幕瓦片统计所有可见透明图元的投影覆盖面积与叠层，不触发 GPU 读回或管线停顿，同时生成按有效填充率排序的前 8 名贡献实体。
- 所有指标均输出在 `RenderStats::overdraw`、Player `--playtest-ipc` 的 `quality` 字段、移动端 `Genesis profile` 日志以及 Editor 的 Debugger / Pipeline / Frame Profiler 中。

| 字段 | 含义 |
| --- | --- |
| `overdraw_raw_fill` / `overdraw_effective_fill` | 未优化全分辨率投影填充倍数与剔除、紧致裁剪、半分辨率后的实际着色填充倍数（`1.0` 表示铺满一屏） |
| `overdraw_max_layers` / `overdraw_hot_tiles_pct` | 屏幕瓦片峰值重叠透明层数，以及有效着色成本超过 `4.0x` 的瓦片占比 |
| `transparent_draws` / `overdraw_additive_merged` | 透明阶段实际提交的 RHI 绘制次数，以及通过屏幕掩码拓扑合批减少的切换次数 |
| `overdraw_depth_splits` | 透明阶段解绑并采样场景深度的通道拆分次数 |
| `overdraw_tight_particles` | 使用紧致裁剪或八边形公告板绘制的粒子数量 |
| `overdraw_half_res_particles` / `overdraw_half_res_passes` | 进入半分辨率缓冲的公告板粒子数量与双边上采样合成次数 |
| `overdraw_culled_occluded` / `overdraw_culled_budget` / `overdraw_culled_near_size` | 分别被前向透射率遮挡剔除、层数预算、近屏尺寸上限裁掉的粒子数量 |

## 优化策略与场景配置

在 `.scene.json` 的 `render` 对象或 Lua `renderer.settings` 中可配置以下字段。未写入时沿用默认值，旧场景保持原有渲染行为。

```json
{
  "render": {
    "transparent_batch_coalescing": true,
    "transparent_tight_billboards": true,
    "transparent_alpha_discard": true,
    "transparent_particle_resolution": "auto",
    "transparent_auto_half_res_fill": 1.2,
    "transparent_transmittance_cull": true,
    "transparent_max_particle_screen_size": 0.45,
    "transparent_overdraw_budget": 0
  }
}
```

| 配置项 | 默认值 | 原理与边界 |
| --- | --- | --- |
| `transparent_batch_coalescing` | `true` | 用 `8 x 8` 屏幕占用位掩码做拓扑合批，在不改变任何重叠非加法图元前后关系的前提下，合并屏幕不重叠与可交换加法批次，同时优先延续半分辨率与深度采样 Pass |
| `transparent_tight_billboards` | `true` | 纹理加载和内置程序贴图生成时自动计算非零 Alpha 外接矩形与对称切角（外扩 1.5 纹素保护双线性滤波），在光栅化前裁掉空白方角，CPU 与 GPU 公告板共用同一包络；序列帧贴图自动保持整块矩形 |
| `transparent_alpha_discard` | `true` | 软粒子在采样粒子贴图前先根据深度淡出丢弃被遮挡片元，并对透明粒子/拖尾中 `alpha <= 0.002` 的空纹素执行丢弃；不影响 2D UI 和不透明批次 |
| `transparent_particle_resolution` | `"full"` | 支持 `full`、`half`、`auto`。`half` 将连续的 CPU/GPU 公告板粒子渲染到 1/2 宽高 `RGBA16F` 缓冲（保留精确透射率，兼容 Alpha 与加法混合），再通过 4 采样深度感知双边上采样合回全分辨率目标，网格粒子与透明网格保持全分辨率；`auto` 依据 `transparent_auto_half_res_fill` 带迟滞自动切换 |
| `transparent_transmittance_cull` | `false` | 按由近及远扫描 CPU 公告板粒子，基于纹理中心核最低透明度保守累计瓦片透射率，跳过完全藏在前方浓烟后的后排粒子（透射率 `<= 0.02`）；中空环形贴图中心透明度为 0，不会误剔除 |
| `transparent_max_particle_screen_size` | `0` | 设大于 0 时（如 `0.45`），在粒子投影高度超过阈值到 `1.5x` 区间平滑淡出并在超出后剔除，防止相机穿过烟雾时整屏爆帧 |
| `transparent_overdraw_budget` | `0` | 设大于 0 时（如 `8`..`16`），限制每个屏幕瓦片上提交的 CPU 公告板粒子层数上限 |

另外，拖尾与世界精灵在已开启的深度采样 Pass 中会自动沿用硬深度比较，避免穿插在软粒子之间时反复中断渲染通道；无扰动力的 GPU 粒子发射器也会按保守包围球参与视锥剔除。

## 桌面性能对照

在 Apple M4 Max 上使用 Release `genesis_player --playtest-ipc`，固定步长 1/60 秒。每组预热 60 帧、采样 180 帧，交替顺序重复三轮合计 540 帧。对比四档配置：`raw`（关闭合批/裁剪/丢弃/全分辨率）、`tight`（开启合批+紧致裁剪+丢弃/全分辨率）、`half`（再开半分辨率）、`mobile`（再开透射率剔除）。单位为 ms。

**标准实验场景（`overdraw_lab.scene.json`，960 x 540，raw fill 7.79x）**

| 后端 | raw 帧 P50 / GPU P50 | tight 帧 P50 / GPU P50 | half 帧 P50 / GPU P50 | Draw Calls（raw -> tight） |
| --- | ---: | ---: | ---: | ---: |
| Metal | 0.3565 / 0.2432 | 0.3388 / 0.2258 | 0.3598 / 0.3192 | 136 -> 15 |
| Vulkan | 0.4629 / 0.2846 | 0.4060 / 0.2432 | 0.4464 / 0.3146 | 136 -> 15 |
| WebGPU | 1.3201 / 0.4067 | 0.6540 / 0.3086 | 0.7484 / 0.2839 | 136 -> 15 |

在 M4 Max 桌面低分辨率（960 x 540）下，中等填充率（7.79x）主要受 Draw Call 驱动，合批与紧致裁剪立刻降低三端耗时；半分辨率引入一次额外的全屏双边合成通道，只有在高填充率或移动端带宽受限时才体现明显净收益，这正是提供 `auto` 模式的原因。

**重填充压力场景（1280 x 720，420+ 大尺寸重叠烟雾/火星，raw fill 45.94x）**

| 后端 | raw 帧 P50 / GPU P50 | tight 帧 P50 / GPU P50 | half 帧 P50 / GPU P50 | mobile 帧 P50 / GPU P50 | 有效填充（raw -> mobile） |
| --- | ---: | ---: | ---: | ---: | ---: |
| Metal | 0.6832 / 0.8357 | 0.6063 / 0.6780 | 0.5314 / 0.5191 | 0.5090 / 0.4856 | 45.85x -> 8.17x |
| Vulkan | 0.7349 / 0.6905 | 0.6439 / 0.5893 | 0.5986 / 0.4618 | 0.5949 / 0.4784 | 45.85x -> 8.17x |
| WebGPU | 2.1676 / 1.1611 | 1.0805 / 0.5516 | 1.2307 / 0.7768 | 1.2451 / 0.7389 | 45.85x -> 8.17x |

重填充场景下，Metal GPU P50 下降 41.9%（P95 下降 31.3%），Vulkan GPU P50 下降 33.1%，WebGPU 帧耗时下降 50.2%，同时透射率剔除裁掉 47 个被浓烟遮挡的后排粒子。注：该压力场景中大尺寸烟雾与中列火星的 `8 x 8` 掩码相交导致半分辨率拆成多次合成，在原生 WebGPU 上单次通道切换开销偏高，因此 `tight` 反而低于 `half`。

## 验证记录

- [专项测试](../tests/test_m35_overdraw.cpp) 在 OpenGL 4.1、Vulkan、Metal、WebGPU 四后端共执行 9 个用例、319 项检查全部通过，零报错且跨后端一致。实测批次合并色差 0.000006（绘制从 135 降至 8，OpenGL 191 降至 7）、紧致裁剪与丢弃色差 0.000092、半分辨率双边上采样色差 0.000831、透射率剔除色差 0.000001。
- 其余 16 组桌面渲染/粒子/材质/阴影/FrameGraph 回归、Editor 核心测试（901 项检查）、Material Graph UI 测试与组件 Schema 测试全部通过。第 60 帧四后端截图以 Metal 为基准，Vulkan 与 WebGPU 最大单通道差值均为 1/255，OpenGL 为 2/255。
- 同场景包 `OverdrawFX.gpkg` 已在 Editor（3D 正常、3D 热力图与图例、Game 导入包）、Chrome WebGPU 以及移动模拟器实测。本轮未在实体手机上安装运行。

实现入口包括 [过绘分析与 Alpha 包络](../src/genesis/renderer/transparent_overdraw.hpp)、[透明队列与半分辨率合成](../src/genesis/renderer/render_system_frame.cpp)、[双边上采样着色器](../src/genesis/renderer/shaders/post/transparent_composite.frag)、[热力图着色器](../src/genesis/renderer/shaders/post/overdraw_heatmap.frag)、[Editor Debugger 面板](../editor/ui/bottom_panels.cpp) 与 [Viewport 图例](../editor/ui/viewport_3d.cpp)。
