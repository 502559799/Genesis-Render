# Mesh / Task Shader 与 Meshlet 渲染管线验收说明

[Meshlet Rotunda 示例场景](../assets/scenes/p16_mesh_shader_showcase.scene.json) 展示了 P1-6 的 Mesh / Task Shader（及跨后端 Meshlet 回退）能力：场景中央放置高面数 PBR `DamagedHelmet.glb`（15,452 三角形），周围环绕 18 座高细分 `sphere` / `torus` 雕塑（`detail=64/48`）与大理石底座，共切分为 **2,037 个** 64 顶点 / 124 三角形 Meshlet 簇，并叠加 4 级联 CSM 阴影、6 盏 Forward+ 动态点光和 IBL 环境光。交互脚本位于 [p16_mesh_shader_showcase.lua](../assets/scripts/p16_mesh_shader_showcase.lua)。

## 人工验收步骤

从仓库根目录启动 Editor（默认使用 Metal 3 后端加载示例场景）：

```sh
build/bin/genesis_editor --backend metal --workspace game --scene assets/scenes/p16_mesh_shader_showcase.scene.json
```

1. **实时交互验收（Game 工作区或独立 Player）**：
   - 查看顶部 HUD 状态栏：在 Apple Silicon（macOS 13+）上显示 **`Path: metal_mesh_task | Meshlets: ~1208 vis / ~198 frustum / ~631 cone (2037 total)`**，表示正运行真硬件 Metal 3 `[[object]]` + `[[mesh]]` 管线。
   - 默认进入 **`View: Meshlets`** 彩色簇视图：观察 `DamagedHelmet.glb`、球体与圆环均被切分为空间紧凑的 64v/124t 彩色斑块。点击 `View: Meshlets` 依次切换 `Meshlets -> Cone -> PBR`：
     - **`View: Cone`**：查看逐 Meshlet 精确法锥剔除比值热力图（与 `dot(v, axis) >= cutoff * dist + radius` 严格等价，且 `Freeze` 时对齐冻结剔除相机 `u_cull_camera`）：正对安全区为**翠绿** → 掠角接近轮廓为**金黄** → 逼近法锥剔除边界为**橙色** → `>= 1.0`（会被法锥剔除的精确簇集合）为**鲜红**；法锥过宽/双面/镜像缩放的不可剔除簇标为**灰蓝**。
     - **`View: PBR`**：与取消勾选 `MeshShd`（回切传统顶点着色器）对比，验证完整 PBR + IBL + CSM 阴影 + Forward+ 光照像素级一致。
   - 勾选 **`Freeze`** 后勾选 **`Orbit`**（或切到 `3D` 视口绕到雕塑背面）：清晰可见亮绿色冻结视锥线框，以及**每个球体、圆环与头盔背对冻结相机的那一半被硬件 Object Shader 的背面法锥剔除直接削空成“蛋壳”**；此时在 **`View: Cone`** 下取消勾选 **`Cone`**，原本被剔掉的背面半球会瞬间以**纯鲜红色**完整补回，重新勾选 **`Cone`** 则所有红色簇精确消失，直观验证逐 Meshlet 背面法锥剔除的精确边界。
2. **Editor Pipeline 工作区与能力矩阵验收**：
   - 切换到 **`Pipeline`** 工作区，展开顶部 **`Mesh / Task Shader (Meshlets)`** 折叠栏，可实时切换 `Mesh Shader`、`Frustum Cull`、`Cone Cull`、`Freeze Cull` 和 `View` 模式并查看统计。
   - 打开 **`Pipeline -> Capabilities`**（或加载 `rhi_diagnostics.scene.json`）：
     - Metal（Apple7+/Metal3）：`mesh_shader`、`task_shader`、`meshlet_pipeline` 均为 **`Full / Native (metal_mesh_task)`**。
     - Vulkan（本机 MoltenVK 1.2）：`mesh_shader` / `task_shader` 诚实标为 `DriverLimited`（`Missing VK_EXT_mesh_shader`），`meshlet_pipeline` 标为 `Degraded (compute_meshlet_cull)`；在暴露 `VK_EXT_mesh_shader` 的 Vulkan GPU 上自动启用 `vk_mesh_task` 原生路径。
     - WebGPU：`mesh_shader` / `task_shader` 标为 `ApiLimited`，`meshlet_pipeline` 标为 `Degraded (compute_meshlet_cull)`。
     - OpenGL 4.1：`meshlet_pipeline` 标为 `Degraded (cpu_meshlet_cull)`。
3. **自动化测试复现**：

```sh
for b in metal vulkan opengl webgpu; do
  build/bin/genesis_tests --backend $b --filter p16_mesh_shader || exit 1
done
python3 tests/test_shader_generation.py
build/bin/genesis_editor_tests
```

## 核心实现与四后端边界

| 模块 | 实现要点 | 约束与边界 |
|---|---|---|
| **RHI Mesh / Task 抽象**（`rhi_desc.hpp`、`rhi.hpp`、四后端、`hybrid_scheduler.*`） | 新增 12B `DrawMeshTasksIndirectCommand`、`BufferAccess::IndexRead`、`PipelineDesc::is_mesh_pipeline`（含 task/mesh 工作组尺寸与 payload 字节数）及 `RHICommandBuffer::drawMeshTasks` / `drawMeshTasksIndirect`。Metal 3 在 Apple7+/Metal3 上自动启用 `MTLLanguageVersion3_0` 与 `MTLMeshRenderPipelineDescriptor`；Vulkan 在暴露 `VK_EXT_mesh_shader` 时协商启用扩展并加载 `vkCmdDrawMeshTasksEXT` / `vkCmdDrawMeshTasksIndirectEXT`。 | OpenGL 4.1 与 WebGPU Core 无标准 Mesh Shader，保持诚实上报并走便携 Meshlet 回退，不伪装原生硬件支持。 |
| **空间局部性 Meshlet 建簇器**（`meshlet.hpp` / `meshlet.cpp`） | 基于三角形边邻接 + 共享顶点优先的贪心建簇算法，将任意静态网格切分为 ≤ 64 顶点、≤ 124 三角形的紧凑簇，预计算局部包围球与保守背面法锥（`cone_cutoff = sin(alpha)`），打包为 64B `GpuMeshlet`（std430）与 1 uint32/三角形紧凑局部索引；对负缩放或双面材质自动禁用背面法锥剔除避免误剔。 | 蒙皮动画、透明物体或非静态顶点流自动保持常规渲染路径，默认 `mesh_shader = false` 保证所有既有场景零回归。 |
| **原生硬件 Object+Mesh 与跨后端回退着色器**（`meshlet_metal.metal`、`meshlet.task/.mesh`、`meshlet_cull.comp`、`pbr_meshlet.vert/.frag`） | Metal 3 原生 `object_main`（32 线程/组）在片上 `object_data` payload 压缩存活 Meshlet 并动态调用 `set_threadgroups_per_grid`，`mesh_main`（64 线程/组）直接零拷贝读取 88B `Vertex` 缓冲并输出至共享 `scene/pbr_meshlet.frag`；Vulkan 提供编译验证通过的 SPIR-V 1.4 `meshlet.task` / `meshlet.mesh`；Vulkan MoltenVK / WebGPU 走 `meshlet_cull.comp` + `drawIndexedIndirect`，OpenGL 4.1 走同公式 CPU 剔除 + `glDrawElementsIndirect`。 | 新增的 3 个便携着色器均已通过 `wgpu-native` 真 Naga WGSL 校验器零报错验证（`p16_mesh_shader_gpu.wgsl_naga_validation`）；原有 32 个着色器 WGSL 完整保留未破坏。 |

## 场景 JSON 与脚本接口

- `render` 区块新增字段：`mesh_shader`（默认 `false`）、`meshlet_frustum_cull`（默认 `true`）、`meshlet_cone_cull`（默认 `true`）、`meshlet_freeze_cull`（默认 `false`）、`meshlet_debug_mode`（`0` PBR / `1` Meshlets / `2` Cone）。
- 脚本反射接口：`renderer.settings.{mesh_shader, meshlet_frustum_cull, meshlet_cone_cull, meshlet_freeze_cull, meshlet_debug_mode}`，只读统计 `renderer.{meshlet_total, meshlet_visible, meshlet_frustum_culled, meshlet_cone_culled, meshlet_draws, meshlet_path}`，以及方法 `renderer:resetFrozenMeshletCull()`。
