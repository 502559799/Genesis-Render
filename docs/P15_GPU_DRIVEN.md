# GPU Driven、间接绘制与 GPU 剔除验收说明

[Monolith Citadel 示例场景](../assets/scenes/p15_gpu_driven_showcase.scene.json) 展示了 P1-5 的 GPU Driven 间接绘制与 GPU 剔除能力：场景内包含 **1,296 个**共享 3 种基础网格（`box` / `cylinder` / `sphere`）与 5 种 PBR 材质的巨柱方阵实例、1 盏 4 级联 CSM 主方向光以及 16 盏 Forward+ 动态点光。交互 HUD 与视角脚本位于 [p15_gpu_driven_showcase.lua](../assets/scripts/p15_gpu_driven_showcase.lua)。

## 人工验收步骤

从仓库根目录启动 Editor（默认加载示例场景）：

```sh
build/bin/genesis_editor --backend metal --workspace game --scene assets/scenes/p15_gpu_driven_showcase.scene.json
```

1. **实时交互验收（Game 工作区或独立 Player）**：
   - 观察顶部 HUD 状态栏：`Path: gpu_compute_indirect | Batches: 6 | Inst: ~500 vis / ~790 culled (1296 total) | Indirect: 6 (+Sh 24) | Draws: ~35`。
   - 取消勾选 **`GPU Driven`** 再重新勾选：对比总 `Draws` 从 **30+ 暴涨至数千次** 再瞬间回落至个位数间接绘制，同时观察画面颜色与阴影与传统逐 DrawCall 路径完全一致。
   - 勾选 **`Freeze Frustum`**，再勾选 **`Orbit Cam`**（或切到 `3D` 编辑视口右键旋转相机）：画面会出现亮绿色冻结视锥线框，可以看到**线框内所有巨柱与阴影完整保留，线框外被 GPU Compute 剔除的实例全部消失**，直观证明 GPU 视锥剔除真实生效。
   - 点击 **`MaxDist: Off`** 切换 `Off -> 38m -> 58m`，验证 GPU 侧距离裁剪按球体包围半径实时剔除远处塔楼。
   - 取消勾选 **`GPU Cull`**，确认剔除数归零、全量 1,296 个实例仍通过 6 次间接实例化绘制完成渲染。
2. **Editor Pipeline 工作区与 3D 视口验收**：
   - 切换到 **`Pipeline`** 工作区，展开顶部 **`GPU Driven / Indirect Culling`** 面板，可在 Forward、FrameGraph、Visual Pipeline Graph 与 3D 视口下实时切换 `GPU Driven`、`GPU Frustum Cull`、`Freeze Cull Frustum`、`Max Dist` 和 `Min Batch`，并查看实时提交/可见/剔除实例数及间接绘制统计。
   - 打开 **`Pipeline -> Capabilities`**（或运行诊断场景），核对能力矩阵新增项 `gpu_driven`：Metal / Vulkan / WebGPU 显示 `Full (gpu_compute_indirect)`，macOS OpenGL 4.1 诚实显示 `Degraded (cpu_cull_indirect)`（原因：`ApiLimited`，OpenGL 4.3 以下无 Compute Shader/SSBO）。
3. **自动化测试复现**：

```sh
for b in metal vulkan opengl webgpu; do
  build/bin/genesis_tests --backend $b --filter p15_gpu_driven || exit 1
done
python3 tests/test_shader_generation.py
build/bin/genesis_editor_tests
```

## 核心实现与四后端边界

| 模块 | 实现要点 | 约束与边界 |
|---|---|---|
| **RHI 间接绘制与同步原语**（`rhi_desc.hpp`、`rhi.hpp`、四后端、`hybrid_scheduler.*`） | 新增 16B `DrawIndirectCommand`、20B `DrawIndexedIndirectCommand`、`BufferAccess::IndirectCommandRead`、`ResourceBinding::read_only` 以及 `RHICommandBuffer::drawIndirect` / `drawIndexedIndirect`。Vulkan 在驱动支持时自动启用 `VkPhysicalDeviceFeatures::multiDrawIndirect` 并在 `bufferBarrier` 补齐 `VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT` 与 `VERTEX_SHADER` 读取屏障；WebGPU 在 `webgpu_spirv.cpp` 为 Vertex 阶段只读 SSBO 补齐 `OpDecorate NonWritable` 以匹配 `ReadOnlyStorage`。 | 统一设 `first_instance = 0`，将批次可见表偏移经 16B Push Constants 传入，规避 WebGPU `indirect-first-instance` 可选特性与 OpenGL 4.1 `gl_InstanceID` 起始偏移差异。 |
| **Compute GPU 剔除与流压缩**（`scene/gpu_cull.comp`、`gpu_driven.*`） | Vulkan / Metal / WebGPU 主路径在 RenderPass 之前每帧上传一次 `GpuInstanceData`（160B std430，按 `frames_in_flight` 环形缓冲防写竞争），对主视角、Editor 视角及最多 4 个 CSM 阴影级联分别派发 `scene/gpu_cull.comp` 执行 6 平面球体视锥 + 最大距离裁剪，用 `atomicAdd` 累加 `DrawIndexedIndirectCommand.instance_count` 并写入紧凑 `GpuVisibleIndices`，插入 `ShaderWrite -> IndirectCommandRead / ShaderRead` 屏障后直接执行 `drawIndexedIndirect`。 | `scene_loader.cpp` 新增单场景加载期网格去重缓存，使相同程序化几何体与静态模型自动共享 `GpuMesh*`（同步降低显存占用）。蒙皮网格、透明物体、低于 `min_batch` 阈值的孤立物体以及反馈采样材质自动走常规回退路径，保证既有场景零回归。 |
| **实例化 PBR 与 CSM 阴影着色器**（`scene/pbr_mesh_instanced.vert`、`scene/shadow_depth_instanced.vert`） | 直接复用现有 `scene/pbr_mesh.frag` 与 `scene/shadow_depth.frag`，完整保留 Cook-Torrance PBR、IBL、4 级联 CSM 阴影与 Forward+ 分块光照；set 2 使用 binding 1/2 避免与 `PerDraw`（binding 0）冲突。 | 3 个新着色器均生成 GLSL / SPIR-V 1.1 / MSL 2.1 及规范 WGSL，且通过本机 `wgpu-native` 真 Naga 校验器零报错验证（`p15_gpu_driven_gpu.wgsl_naga_validation`）；原有 29 个着色器 WGSL 完整保留未破坏。 |
| **OpenGL 4.1 诚实降级路径**（`gpu_driven.cpp`、`capabilities.cpp`） | macOS OpenGL 上限为 4.1 Core（无 Compute Shader 与 SSBO），因此采用同口径 CPU 球体视锥剔除 + 128 实例 `std140` UBO 分块（16,384B = GL 4.1 规范保底上限）+ 真实 `glDrawElementsIndirect` 间接绘制，并在能力矩阵与 `RenderStats` 中明确上报 `cpu_cull_indirect`。 | 不伪装 GPU Compute 剔除；1,296 实例在该路径下仍将 DrawCalls 从数千次压缩到十余次 `glDrawElementsIndirect`。 |

## 场景 JSON 与脚本接口

- `render` 区块新增字段：`gpu_driven`（默认 `true`）、`gpu_cull`（默认 `true`）、`gpu_cull_freeze_camera`（默认 `false`）、`gpu_cull_max_distance`（默认 `0.0`）、`gpu_driven_min_batch`（默认 `2`）。
- 脚本反射接口：`renderer.settings.{gpu_driven, gpu_cull, gpu_cull_freeze_camera, gpu_cull_max_distance, gpu_driven_min_batch}`，只读统计 `renderer.{gpu_driven_batches, gpu_driven_submitted, gpu_driven_visible, gpu_driven_culled, gpu_driven_indirect_draws, gpu_driven_shadow_draws, gpu_driven_path}`，以及方法 `renderer:resetFrozenCullFrustum()`。
