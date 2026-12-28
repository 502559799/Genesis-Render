# M3-3 网格表面特效

**Surface FX** 是 MeshInstance3D 材质上的一项 Shading Model。可以在同一网格上组合背景扭曲、溶解、菲涅耳轮廓光和深度淡化。适合热浪、护盾、消失中的道具和贴地能量场。需要大量独立运动的碎片或烟雾时，使用 [ParticleEmitter3D](M32_PARTICLE_SURFACES.md)。需要保留原有材质受光时，使用 [M3-4 Surface FX Layer](M34_SURFACE_LAYERS.md)。

## 在 Editor 中验收

用本次构建的 Editor 打开 [surface_fx_lab.scene.json](../assets/scenes/surface_fx_lab.scene.json)，切到 **Game**，建议用 16:9。场景由组件搭建，四个球各有独立材质。选中下表对应实体，在右侧 **MeshInstance3D → Shading Model → Surface FX** 调节。为便于对照，可先把 A、B 的 **Flow Speed** 设为 0，固定噪声图案。悬停滑条可看说明。

| 选中的实体和材质 | 操作 | 画面上看哪里 |
| --- | --- | --- |
| A / Distortion · Warp | 将 Distortion 从 0.076 拉到 0，再恢复 | 球内蓝色网格从弯曲变直，球外直线保持原样。Base Color 的 Alpha 为 0.12，升至 1 会遮住背景 |
| B / Dissolve · Ember | 将 Dissolve 从 0 调到 0.45，再到 1 | 球从完整变成带有金色灼烧边缘的碎片，最后完全消失。中间值时调 Edge Width 可改变灼烧带宽度 |
| C / Fresnel · Halo | 将 Fresnel 从 3.2 拉到 0，再恢复。将 Fresnel Power 从 2.2 调到 8 | 青色轮廓先消失再恢复，球心接近原色。指数增大后亮边变窄 |
| D / Depth Fade · Mist | 将 Depth Fade 从 0.76 拉到 0，再恢复 | 紫色球和深蓝色椭球相交的位置从渐隐变成硬切线。紫色球仍被前面的实体遮挡 |

可以撤销、重做参数调整，保存副本再重新打开。复用同一材质的对象会一起更新，单独编辑前点 **Make Unique**。保留导入模型原始材质时，**Override all slots** 会把首个子网格材质的副本应用到全部槽位，适合整件模型使用同一种效果时操作。

## 配置与工作原理

在场景的 `materials` 数组中定义材质，再用网格实体的 `material` 引用名称。

```json
{
  "name": "Shield",
  "shading": "surface_fx",
  "base_color": [0.03, 0.19, 0.44, 0.12],
  "distortion": 0.025,
  "fresnel": 2.0,
  "fresnel_power": 3.0,
  "edge_color": [0.05, 0.6, 1.0],
  "depth_fade": 0.2,
  "flow_speed": 0.4
}
```

Lua 也可以读取和修改相同的材质属性。例如在示例场景加载后运行下列代码，可固定橙色球的图案，再控制消失进度。

```lua
local m = renderer:findMaterial("Ember")
m.flow_speed = 0
m.dissolve = 0.65
m.edge_color = color(3.4, 0.64, 0.038)
```

| 参数 | 默认值 | 范围和含义 |
| --- | --- | --- |
| `distortion` | 0 | 0 到 0.25，以目标高度为单位。法线和噪声共同决定偏移，在屏幕边缘衰减 |
| `dissolve` | 0 | 0 到 1，丢弃噪声低于阈值的片元。阈值与消失面积不成正比。到 1 时跳过该网格表面绘制 |
| `edge_width` | 0.06 | 0 到 0.5，溶解边缘所占的噪声值区间 |
| `edge_color` | [0.15, 0.85, 1] | 线性 HDR RGB，每通道 0 到 16。溶解边和菲涅耳共用。光晕扩散需另外开启 Bloom |
| `fresnel` / `fresnel_power` | 0 / 3 | 强度 0 到 16，指数 0.1 到 16。轮廓光强度随视线与表面法线趋近垂直而增加 |
| `depth_fade` | 0 | 0 到 100，沿相机前向的世界空间距离。只对有可采样深度且启用深度测试的目标生效 |
| `noise_scale` | 4 | 0.1 到 64，每个局部坐标单位的噪声格数。数值越大图案越细 |
| `flow_speed` | 0 | -8 到 8，控制扭曲和溶解图案的流动，负数反向。不会自动推进溶解阈值 |

- 旧材质的模式编号与默认值保持不变。只有显式选择 `surface_fx` 才使用该着色器。切回原模式时保留特效参数，未调整的默认参数不写入场景。旧版 Editor 和 Player 需要升级才能显示新模式。
- Surface FX 进入透明队列，使用底色、发光、相应贴图及 UV。它不写深度，不计算 PBR 灯光，保留但旁路 [Material Graph](M14_MATERIAL_GRAPH.md)。Pipeline Graph 的 Scene Pass 需包含透明层。关闭扭曲时可选 Alpha 或 Additive 混合。
- 扭曲使用 Alpha 混合。底色 Alpha 决定底色与扭曲背景的混合比例。背景来自该透明列表中第一件玻璃或扭曲材质绘制前的同尺寸颜色快照，后续使用者共享。多层重叠不会逐层折射，屏幕外的内容也无法采样。多相机、多次绘制列表或独立 CommandBuffer 绘制可能各自抓取背景。
- 深度淡化复用 M3-2 的深度采样，按逆投影还原视空间深度。透明度乘以 `clamp((场景深度 - 表面深度) / depth_fade, 0, 1)`。相邻的淡化表面和软粒子可共享一次深度附件切换，无需整屏深度复制。其他不写深度的透明物体无法作为遮挡源。无可用深度时保留普通表面，缺少可用颜色快照时关闭扭曲。

## 调试与回归

Player 的 `inspect` 和 `profile` 返回值中的 `quality`，以及移动端 `--profile` 日志，均提供下列字段。示例按单相机一帧统计。

| 字段 | 期望 | 含义 |
| --- | ---: | --- |
| `surface_fx_draws` | 4 | 特效表面实际提交的索引绘制次数 |
| `surface_fx_depth_passes` | 1 | 由特效表面发起的深度采样通道次数。接续软粒子时计入先发起的 `particle_depth_passes` |
| `background_captures` | 1 | 玻璃和扭曲合计成功抓取背景的次数 |
| `surface_fx_fallbacks` | 0 | 因缺少请求的颜色或深度输入而降低效果的绘制次数 |

```sh
cmake --build build --target GenesisPlayer GenesisTests GenesisEditor GenesisEditorTests GenesisMaterialGraphTests -j 8
SDL_AUDIODRIVER=dummy build/bin/genesis_tests --filter m33 --all-backends
SDL_AUDIODRIVER=dummy build/bin/genesis_editor_tests
build/bin/genesis_material_graph_tests
python3 -B tools/test_studio_component_schema.py
build/bin/genesis_player --scene assets/scenes/surface_fx_lab.scene.json \
  --backend metal --headless --width 960 --height 540 --frames 60 \
  --fixed-dt 0.016666667 --screenshot /tmp/genesis-m33.png
```

[专项测试](../tests/test_m33_surface_fx.cpp) 在 Apple M4 Max 四后端共运行 9 个用例、498 项检查，全部通过。覆盖 Lua、参数边界、暂停、玻璃与扭曲共享背景、切回 Unlit、透视与正交遮挡、调整分辨率、FrameGraph 和无深度自定义目标。480 × 270 测试中逐个关闭扭曲、溶解、菲涅耳、深度淡化，RGB 任一通道差值至少 6/255 的像素分别为 3921、2886、4204、1053（OpenGL 的深度淡化为 1054）。其他栏均为 0。

固定 1/60 秒步长，960 × 540 第 60 帧相对 Metal，Vulkan 经 MoltenVK、原生 WebGPU 的 RGB 差值为 0。macOS OpenGL 4.1 平均绝对差为 0.000690/255。518400 个像素中有 5 个的通道差值超过 3/255，位于扭曲球下缘和底座边缘，最大差值 189/255。

Editor 896 项检查、材质和管线图 UI 测试、组件描述 8 项测试通过。四后端回归涵盖 `m32`、`m31`、`particles`、`m12`、`m14`、`m22`、`m23`、`m24`、`p21_motion`、`framegraph`、`editor_render_path` 和 `commandbuffer`。

演示包通过 CLI 校验，错误和警告均为 0。Editor 分别通过导入包和打开源场景核对了 Game 与 3D 视图。相同的运行时场景已在 Chrome WebGPU、Android API 35 模拟器 Vulkan（2220 × 1080）和 iOS 18.1 模拟器 Metal（2556 × 1179）运行并核对截图。三端的四项计数均符合上表，预热均创建 7 条图形管线，首帧新建和失败均为 0。iOS 设备版本已构建，仍需签名。此轮没有在实体手机上运行。

## 桌面性能对照

Apple M4 Max，Release Player，960 × 540 离屏，固定步长 1/60 秒。通过 `--playtest-ipc` 打开场景，执行 `{"op":"profile","warmup":60,"samples":180}`。每组用独立进程跑三轮，第二轮反转组别顺序。合并 540 帧，帧耗时取 `wall_ms`，GPU 耗时取异步时间戳 `gpu_ms`，下表单位均为 ms。

保持场景、相机、网格、透明排序及分辨率相同。**Unlit** 将四个球改为普通 Unlit、Transparent。**全关** 保留 Surface FX，将四个球的 distortion、dissolve、fresnel、depth_fade 全置零。**关闭扭曲** 只将示例的 distortion 置零。**完整** 使用示例原值。

| 后端 | 组别 | 帧 P50 | 帧 P95 | GPU P50 | GPU P95 | 绘制次数 |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Metal | Unlit | 0.2448 | 0.3676 | 0.1236 | 0.1649 | 17 |
| Metal | 全关 | 0.2352 | 0.3613 | 0.1207 | 0.1701 | 17 |
| Metal | 关闭扭曲 | 0.2466 | 0.3796 | 0.1402 | 0.1887 | 17 |
| Metal | 完整 | 0.2608 | 0.4333 | 0.1608 | 0.2305 | 18 |
| Vulkan | Unlit | 0.2732 | 0.4025 | 0.1426 | 0.2052 | 17 |
| Vulkan | 全关 | 0.2705 | 0.4073 | 0.1399 | 0.1912 | 17 |
| Vulkan | 关闭扭曲 | 0.2964 | 0.4422 | 0.1593 | 0.2156 | 17 |
| Vulkan | 完整 | 0.3241 | 0.5002 | 0.1964 | 0.2422 | 18 |
| 原生 WebGPU | Unlit | 0.3898 | 0.4650 | 0.1073 | 0.1280 | 17 |
| 原生 WebGPU | 全关 | 0.4047 | 0.4959 | 0.1049 | 0.1227 | 17 |
| 原生 WebGPU | 关闭扭曲 | 0.4324 | 0.5474 | 0.1225 | 0.1430 | 17 |
| 原生 WebGPU | 完整 | 0.4745 | 0.5880 | 0.1606 | 0.2339 | 18 |

完整示例相对全关，Metal、Vulkan 和原生 WebGPU 的帧耗时中位数分别增加 0.0256、0.0536 和 0.0698 ms。加入扭曲时总绘制从 17 次增至 18 次，增加一次全屏背景复制。深度淡化增加一次深度附件切换。原生 WebGPU 的 GPU P95 从全关的 0.1227 ms 增至完整组的 0.2339 ms，应同时关注尾部耗时。

示例中的四个球占屏面积有限。移动端应按实际分辨率和重叠面积复测。若带宽受限，先尝试关闭扭曲，确认场景中还有没有玻璃触发背景复制，再检查深度采样通道次数。以上桌面数据不能用于推断手机帧率。
