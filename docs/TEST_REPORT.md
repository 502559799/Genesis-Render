# Genesis Render v2（v7 融合版）- 编译与四后端实机验证报告

> 本报告记录当前分支在 **macOS arm64（Apple M4 Max）** 上的真实原生编译、硬件校验层测试、四后端窗口呈现与跨后端逐像素比对结果。
> 历史报告保存在 `docs/legacy/TEST_REPORT_v6.md`。

## 1. 测试主机与环境

| 项 | 实测配置 |
|---|---|
| 主机 / GPU | Apple M4 Max（macOS arm64，Darwin 27.2.0） |
| 编译器 / 构建 | AppleClang C++17，CMake + Ninja，Release 构建 |
| OpenGL 后端 | OpenGL 4.1 Metal - 91.7（Apple 原生驱动） |
| Vulkan 后端 | Vulkan 1.2.283（LunarG Vulkan SDK / MoltenVK + `VK_LAYER_KHRONOS_validation`） |
| Metal 后端 | Apple Metal 原生 Objective-C++ ARC（MSL 2.1 + `MTL_DEBUG_LAYER=1`） |
| WebGPU 后端 | `wgpu-native` v29 macOS arm64（Metal 后端 + `WGPUSurfaceSourceMetalLayer` 原生窗口呈现） |
| 媒体 / 脚本 | FFmpeg `libavcodec` 直连（4 codecs）；Lua 5.4.4（31 个 RTTI 反射类型） |
| 着色器工具 | `glslangValidator` + `spirv-cross`（23 个着色器含 GLSL / SPIR-V / MSL / WGSL 全变体） |

## 2. 核心功能迁移、方案融合与 Bug 修复范围

1. **v1 能力全量合入**：Filament 风格 `FrameGraph`（无用 Pass 裁剪、瞬时纹理生命周期池化复用、自动 Barrier）、平行光 3×3 PCF 动态阴影贴图、深度重建半球核 SSAO + 双边模糊、HDR 软膝阈值 Bloom、`Lit / Subsurface / Cloth / Unlit` 四种材质模型、Tracy v0.14.1 全链路打点、WebGPU 第四后端。
2. **v2（`pumice` 底座 + `kaolin` 精华融合）**：
   - 多类型关键帧 `AnimationClip / Track / Keyframe`（含 `computeAutoTangents()` Catmull-Rom 自动切线）与 `AnimationPlayer`（跨循环边界含精确整周期步进根运动、重入安全事件回调、队列与 Crossfade）；
   - `AnimationTree`（`ClipNode`、`Blend2Node`、`Add2Node`、`BlendSpace1DNode`、`StateMachineNode`，支持 `*` Any-State 通配符、浮点参数比较表达式与最短路 `travel()`）及版本化 JSON 读写；
   - glTF 多实例共享不可变 `ModelData` 的独立 CPU 骨骼蒙皮（可见网格每帧单次瞬态上传，主场景与动态阴影共享同一流），以及球窝关节（`BallJoint`）物理 Ragdoll 与平滑动画恢复；
   - 确定性固定步长 3D CPU 粒子系统（子步安全 `local_coords`、6 种发射形状、颜色渐变/尺寸曲线、三维旋度湍流场、6 套内置预设、`sweepSphere` 碰撞与真实透明深度排序合批）。
3. **底层与跨后端 Bug 根治**：
   - 修复 Metal 启动黑屏与报错（`SDL_WINDOW_METAL` + Retina Drawable 同步、`D32_SFLOAT_S8_UINT` 深度采样 `Nearest` 过滤、RenderPass 兼容性判定、信号量全路径平衡、原子化着色器生成）；
   - 修复 Vulkan 窗口缩放（Resize）、最小化（`0x0`）挂起恢复、`image_available`/`render_finished` 信号量同步、`D32S8` 纯深度采样视图、`RenderTarget` 自动包含 `SAMPLED_BIT`、Shadow Pass 仅位置顶点布局、以及非帧内 `currentCommandBuffer()` 保护；
   - 修复 FrameGraph / RenderSystem / RayTracing 窗口缩放时描述符集与帧缓冲悬空指针（Use-After-Free），补齐 WebGPU macOS `CAMetalLayer` 窗口呈现与 WGSL 坐标翻转。

## 3. 全量测试结果

### 3.1 四后端全量单元测试 + 硬件校验层（`genesis_tests`）

```bash
MTL_DEBUG_LAYER=1 GENESIS_VALIDATION=1 ./build/bin/genesis_tests
```

```text
tests run      : 268
tests failed   : 0
checks         : 153096
check failures : 0
cross backend  : MATCH
VK-validation  : 0 warnings, 0 errors
MTL_DEBUG_LAYER: 0 warnings, 0 errors
RESULT: PASS
```

跨后端参考场景两两逐像素对比（4 后端 × 6 组配对 × 2 场景 = 12 组）：

```text
pbr:      OpenGL vs Vulkan / Metal / WebGPU, Vulkan vs Metal / WebGPU, Metal vs WebGPU
          -> 全部 mean diff 0.000/255, worst 0, >4 off 0.00% -> MATCH
features: OpenGL vs Vulkan / Metal / WebGPU, Vulkan vs Metal / WebGPU, Metal vs WebGPU
          -> 全部 mean diff 0.000/255, worst 0, >4 off 0.00% -> MATCH
```

（注：汇总行中的 `log errors: 20` 均来自损坏 glTF、非法 JSON、错误脚本等预期负向容错单测。）

### 3.2 着色器构建失败原子性测试

```bash
python3 tests/test_shader_generation.py
# Ran 3 tests in 0.745s -> OK
```

### 3.3 四后端全场景自动化自检（`--selftest`）

```bash
GENESIS_VALIDATION=1 ./build/bin/genesis_demo --backend gl     --headless --selftest
GENESIS_VALIDATION=1 ./build/bin/genesis_demo --backend vulkan --headless --selftest
MTL_DEBUG_LAYER=1    ./build/bin/genesis_demo --backend metal  --headless --selftest
                     ./build/bin/genesis_demo --backend webgpu --headless --selftest
```

| 后端 | 结果 |
|---|---|
| OpenGL | `[selftest] done: 0 error(s)`，exit 0 |
| Vulkan (`VK_LAYER_KHRONOS_validation`) | `[selftest] done: 0 error(s)`，exit 0 |
| Metal (`MTL_DEBUG_LAYER=1`) | `[selftest] done: 0 error(s)`，exit 0 |
| WebGPU (`wgpu-native` v29 / Metal) | `[selftest] done: 0 error(s)`，exit 0 |

### 3.4 四后端真实窗口呈现、UI 面板与跨后端场景截图比对

在真实窗口模式下（开启 `MTL_DEBUG_LAYER=1` 与 `GENESIS_VALIDATION=1`）对 `animation3d`、`particles`、`framegraph` 及完整 ImGui 编辑器界面执行四后端窗口呈现与 `scripts/compare_captures.py` 校验，16 次窗口启动全部 **`0 warnings, 0 errors`**，`failures: []`：

- `animation3d`：`metal` vs `webgpu` `mean_abs_255 = 0.0000`（`max = 0`）；`gl` vs `metal/vulkan/webgpu` `mean_abs_255 = 0.00048`（`max = 1`）。
- `particles`：`vulkan` vs `metal` vs `webgpu` `mean_abs_255 = 0.0000`（`max = 0`）；`gl` vs 其余三端 `mean_abs_255 = 0.00079`（`max = 1`）。
- `framegraph`：`vulkan` vs `metal` `mean_abs_255 = 0.0000`（`max = 0`）；四端均正确输出阴影、SSAO 与软膝 Bloom。
