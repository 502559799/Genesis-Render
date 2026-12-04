# 混合渲染 RHI 与五条后端路径

`hybrid_rt` 从三角网格生成 GBuffer，用同一份几何求阴影、环境遮蔽、镜面反射和一次漫反射间接光，最后执行边缘保持降噪。光照开关、材质、相机和输出约定在五条路径上相同。

## 四层职责

| 层 | 入口 | 职责 |
|---|---|---|
| 渲染和场景 | `RenderScene`、`HybridSceneMesh`、`HybridPipeline` | 管理几何和材质分段，记录一帧各阶段，输出引擎可直接采样的纹理 |
| 公共 RHI | `IRHIGraphics`、`IRHIRayTracing`、`HybridScheduler` | 图形资源、管线、命令、AS、能力查询、延迟录制、读写依赖和屏障 |
| 平台实现 | `rhi/opengl`、`vulkan`、`metal`、`webgpu` | 编码原生绘制、计算和拷贝，负责平台布局、绑定及提交 |
| 工具与验证 | `rt/hybrid_baker`、`genesis_hybrid_bake`、着色器生成脚本和截图验收 | 可移植 AS 烘焙及往返验证、着色器转换、跨后端效果对比 |

`device->rayTracing()` 提供设备选定的实现，`portableRayTracing()` 可显式获取软件 BVH 和 CPU 参考查询。同步 CPU 射线查询、GPU 内联查询、原生 RT PSO/SBT 和间接派发有各自的执行条件。上层通过能力位选择着色器和执行方式。

## 资源与时序

1. 场景用 `RenderScene::uploadHybridMesh` 上传网格并取得稳定索引。`HybridSceneMesh` 引用该索引和按三角形划分的材质区间。引擎调用者可以将已有场景网格、所属场景和材质区间传给 `HybridPipeline::initialize`。示范场景缓存这份引用，切回时复用缓冲。
2. `buildHybridBLAS` 使用同一个 `GpuMesh` 的 VB/IB。光栅与光追共享几何显存。软件构建保留 CPU 网格视图，GPU 上另外存储 BVH、图元顺序与材质。Metal/Vulkan 原生构建从 RHI 缓冲的原生对象读取几何。样例有 3,454 个三角形、197,692 字节共享 VB/IB。
3. 光栅写入世界位置与法线（各 RGBA16F）、反照率与材质（各 RGBA8）以及深度。四张颜色附件通过浏览器 WebGPU 默认附件预算。查询着色器直接采样 GBuffer。
4. 着色器取最近命中或遮挡，计算方向光阴影、六方向 RTAO、一次镜面反射及四个半球方向的一次漫反射 GI。次级命中使用被击中三角形的颜色、粗糙度、金属度和棋格标记。各路径共享 `rayquery_body.glsl` 的光照代码。
5. 降噪取 5×5 邻域，以世界位置、法线、辐射亮度差与像素距离加权，保留硬阴影边缘，再进行显示用 gamma 编码。计算路径将紧密排列的 RGBA8 输出通过 GPU 拷贝写入最终纹理，OpenGL 4.1 片元路径直接写附件。下一阶段通过同一 RHI 纹理显示结果。显式截图才将图像读回 CPU。

计算路径记录 GBuffer、Trace、Denoise、OutputCopy 和 OutputReadiness 五个 pass；GL 4.1 省去拷贝，共四个。调度器依照资源访问和显式依赖排序，在真实 command buffer 上回放并插入屏障。每个 pass 可以独立在 CPU 上录制。当前帧的 graphics / compute / RT 工作在同一物理队列上按序提交。Metal 与原生 Vulkan 的 AS 异步构建另有可等待的 ticket。

场景持有 BLAS 与 VB/IB，必须比引用它们的管线长寿。管线先释放 descriptor、framebuffer、缓冲视图及 TLAS，然后场景可释放 BLAS 和源缓冲。改变内部分辨率时等待在途工作、重建尺寸相关资源并重新绑定。

## 后端执行选择

| 路径 | 查询与输出 | 本地验收覆盖 |
|---|---|---|
| macOS OpenGL 4.1 | 片元着色器通过 `glTexBuffer` 直接读取共享 VB/IB、节点和图元顺序，第二次全屏绘制完成降噪 | Apple M4 Max，离屏和窗口呈现 |
| Vulkan | 满足原生 KHR RT 合约并启用 `VK_KHR_ray_query` 时使用原生 AS 与内联查询。其他设备走计算着色器遍历 BVH | 本机 MoltenVK 的计算路径，离屏和窗口呈现 |
| Metal | `supportsRaytracing` 与系统版本满足时，使用 `MTLAccelerationStructure`、MSL 2.4 内联相交及计算降噪。其余支持计算的设备可使用软件 BVH | M4 Max 原生路径、AS 构建/压缩/更新、离屏和窗口呈现 |
| WebGPU native | wgpu-native 计算着色器遍历 BVH，GPU 内处理行距，macOS 使用 Metal surface | 离屏和窗口呈现 |
| WebGPU 浏览器 | WASM、emdawnwebgpu 和 WGSL。先绘制到持久的 GPU 纹理，在提交阶段获取 canvas 纹理并拷贝，避免 Asyncify 让 canvas 纹理提前失效 | Chrome 实际 canvas、两个包的输入前后截图、五个效果的独立开关 |

原生 Vulkan 另提供 KHR RT PSO、shader group、SBT 池、`TraceRay` 与有条件的间接派发。M4 Max 上的 MoltenVK 无法验收这些扩展。Metal 使用内联相交。软件 BVH 的异步构建、压缩和 refit 实现由 CPU 与 GPU 资源测试覆盖。

## 当前能力边界

- OMM、SER、CLAS 预留了公共描述或能力位，尚无可执行的平台实现。
- Mesh/Task Shader、VRS、虚拟纹理、ReSTIR 和物理多队列并发未纳入本次验收。当前几何 pass 使用索引绘制。
- 混合演示的材质区间引用一个世界空间合并网格，TLAS 中为单位变换实例；可移植画面内核直接遍历该 BLAS。RHI 层另外支持实例变换、mask 和 TLAS 更新。完整 ECS 多实例动态混合渲染、动画网格自动 refit 仍需集成。
- 光照基于一次反射和一次漫反射采样。画面通过不代表功耗、性能或所有显卡驱动均已验证。

## 开发与复测

`python3 scripts/build_inline_query.py` 从同一 GLSL 光照源码生成原生 SPIR-V 和 MSL 2.4。可移植变体由 `scripts/build_shaders.py` 生成。日常编译使用提交的着色器。修改内核后须同时更新两组产物。

`genesis_hybrid_bake --verify assets/models/DamagedHelmet.glb helmet.gshyb` 将 glTF 网格烘焙为可移植 AS 包，检查导入、TLAS 探针和再导出。完整本机图形验收见 [macOS 验收说明](HYBRID_ACCEPTANCE.md)。
