# 混合渲染 RHI 与五条后端路径

`hybrid_rt` 从三角网格生成 GBuffer，用同一份几何求阴影、环境遮蔽、镜面反射和一次漫反射间接光，最后执行边缘保持降噪。光照开关、材质、相机和输出约定在五条路径上相同。

## 方案选择

两款游戏复用 Areola 的画布和绘制。Hybrid 采用 Fovea 的网格 GBuffer、GPU BVH、原生 Vulkan RT 接口和共享调度作为起点，结合 Scoria、Ossicle 将几何归属放在 RenderScene 的做法。Areola 的 CPU 求交图适合离线对照。Ossicle 的屏幕空间 AO 可呈现遮蔽，原题的跨物体反射还需要追踪场景几何。Ocellus 单独派发 GI 的实现也说明，需要通过最终颜色的开关实验验收光照。当前管线将阴影、AO、反射和漫反射 GI 合成到主画面。

## 四层职责

| 层 | 入口 | 职责 |
|---|---|---|
| 渲染和场景 | `RenderScene`、`HybridSceneMesh`、`HybridPipeline` | 管理几何和材质分段，记录一帧各阶段，输出引擎可直接采样的纹理 |
| 公共 RHI | `IRHIGraphics`、`IRHIRayTracing`、`HybridScheduler` | 图形资源、管线、命令、AS、能力查询、延迟录制、读写依赖和屏障 |
| 平台实现 | `rhi/opengl`、`vulkan`、`metal`、`webgpu` | 编码原生绘制、计算和拷贝，负责平台布局、绑定及提交 |
| 工具与验证 | `rt/hybrid_baker`、`genesis_hybrid_bake`、着色器生成脚本和截图验收 | 可移植 AS 烘焙及往返验证、着色器转换、跨后端效果对比 |

`device->rayTracing()` 提供设备选定的实现，`portableRayTracing()` 可显式获取软件 BVH 和 CPU 参考查询。同步 CPU 射线查询、GPU 内联查询、原生 RT PSO/SBT 和间接派发有各自的执行条件。上层通过能力位选择着色器和执行方式。

## 资源与时序

1. 场景用 `RenderScene::uploadHybridMesh` 上传网格并取得稳定索引。`HybridSceneMesh` 引用该索引和按三角形划分的材质区间。引擎调用者可以将已有场景网格、所属场景和材质区间传给 `HybridPipeline::initialize`。示范场景缓存这份引用，切回时复用缓冲。可为同一个网格提供多个仿射变换和材质覆盖。空实例表沿用单个单位变换。
2. `buildHybridBLAS` 使用同一个 `GpuMesh` 的 VB/IB。光栅与光追共享几何显存。软件构建保留 CPU 网格视图，GPU 上另外存储 BVH、图元顺序与材质。Metal/Vulkan 原生构建从 RHI 缓冲的原生对象读取几何。样例的 5 个实例共享 1 个 BLAS、2,208 个独立三角形和 121,048 字节 VB/IB。光栅按材质区间发起索引实例化绘制，样例只需 1 次 draw。
3. 光栅写入世界位置与法线（各 RGBA16F）、反照率与材质（各 RGBA8）以及深度。四张颜色附件通过浏览器 WebGPU 默认附件预算。查询着色器直接采样 GBuffer。
4. 着色器取最近命中或遮挡，计算方向光阴影、六方向 RTAO、一次镜面反射及四个半球方向的一次漫反射 GI。次级命中组合三角形材质与命中实例的颜色、粗糙度和金属度。软件 GPU 路径读取 TLAS 节点和实例顺序，然后在实例局部空间遍历共享 BLAS。局部射线方向保留原始参数化，法线以逆转置变换。硬件查询从原生 TLAS 返回实例索引。各路径共享 `rayquery_body.glsl` 的光照代码。
5. 降噪取 5×5 邻域，以世界位置、法线、辐射亮度差与像素距离加权，保留硬阴影边缘，再进行显示用 gamma 编码。计算路径将紧密排列的 RGBA8 输出通过 GPU 拷贝写入最终纹理，OpenGL 4.1 片元路径直接写附件。下一阶段通过同一 RHI 纹理显示结果。显式截图才将图像读回 CPU。

默认计算路径记录 GBuffer、Trace、Denoise、OutputCopy 和 OutputReadiness 五个 pass。开启 [GPU Ray Queue](P25_PRISM.md) 后，先复位参数、分类屏幕块，再以 IndirectTrace 替代 Trace，共七个 pass。GL 4.1 省去拷贝，共四个。调度器依照资源访问和显式依赖排序，在真实 command buffer 上回放并插入屏障。每个 pass 可以独立在 CPU 上录制。这条链上每一步都读取前一步的结果，仍在图形队列按序执行。调度器支持将显式声明独立、只访问缓冲区的计算 pass 提交到第二条队列，条件和同步约定见 [P1-7](P17_ASYNC_COMPUTE.md)。Metal 与原生 Vulkan 的 AS 异步构建另有可等待的 ticket。

场景持有 BLAS 与 VB/IB，必须比引用它们的管线长寿。管线先释放 descriptor、framebuffer、缓冲视图及 TLAS，然后场景可释放 BLAS 和源缓冲。改变内部分辨率时等待在途工作、重建尺寸相关资源并重新绑定。

## 运行时实例更新

光栅和光追直接引用同一个 GPU 实例表，包含正变换、逆变换和材质覆盖。原生 AS 同时使用平台规定的实例描述。面板的 **Center sphere X** 调用 setInstanceTransform，验证索引与仿射矩阵后更新 TLAS，再更新共享实例表的一行。移动实例时保留 BLAS 和 VB/IB。交互式修改等待在途 GPU 工作完成，适合低频编辑。当前单条管线共享一种基础网格，实例表容量为 64。

**Compare raster / hybrid** 在左半屏显示相同 GBuffer 的直接光照，右半屏保留完整效果。命令行可用 --hybrid-compare 固定相机复现，--hybrid-center-x -0.7 可重放一次 TLAS refit。默认显示全屏混合光照。

## 后端执行选择

| 路径 | 查询与输出 | 本地验收覆盖 |
|---|---|---|
| macOS OpenGL 4.1 | 片元着色器通过 `glTexBuffer` 直接读取共享 VB/IB、节点和图元顺序，第二次全屏绘制完成降噪 | Apple M4 Max，离屏和窗口呈现 |
| Vulkan | 启用原生 AS 和 `VK_KHR_ray_query` 时使用内联查询，无需 TraceRays。其余支持 Compute 的设备走计算着色器遍历 BVH | 本机 MoltenVK 的计算路径，离屏和窗口呈现 |
| Metal | `supportsRaytracing` 与系统版本满足时，使用 `MTLAccelerationStructure`、MSL 2.4 内联相交及计算降噪。其余支持计算的设备可使用软件 BVH | M4 Max 原生路径、AS 构建/压缩/更新、离屏和窗口呈现 |
| WebGPU native | wgpu-native 计算着色器遍历 BVH，GPU 内处理行距，macOS 使用 Metal surface | 三个场景的离屏和窗口呈现通过。窗口被遮挡时暂停提交，恢复可见后重试获取 drawable |
| WebGPU 浏览器 | WASM、emdawnwebgpu 和 WGSL。先绘制到持久的 GPU 纹理，在提交阶段获取 canvas 纹理并拷贝，避免 Asyncify 让 canvas 纹理提前失效 | Chrome 实际 canvas、两个包的输入前后截图、五个效果的独立开关 |

Metal 使用内联相交。软件 BVH 的异步构建、压缩和 refit 实现由 CPU 与 GPU 资源测试覆盖。

### Vulkan Ray Query 独立协商

引擎优先选择同时支持图形和计算的队列族。如果设备只有分离的图形和计算队列，依赖图形队列内计算派发的原生光追路径保持关闭。原生路径还要求加速结构、缓冲区设备地址和 deferred host operations。Vulkan 1.1 通过扩展启用 BDA、描述符索引、SPIR-V 1.4 和着色器浮点控制，1.2 使用已纳入核心的功能。内联查询内核生成 SPIR-V 1.4，查询与管线只请求各自所需的特性位。

| 设备启用且原生模块可用 | Hybrid 路径 | 独立 TraceRays |
|---|---|---|
| 仅 Ray Query | `inline_query`，计算着色器读取原生 TLAS | 关闭，不加载 SBT 和派发入口 |
| 仅 TraceRays | `compute_bvh` | 可用 |
| 两者均可用 | `inline_query` | 可用 |
| 均不可用，支持 Compute | `compute_bvh` | 关闭 |

遇到可恢复的设备创建失败，优先去掉间接派发，再尝试仅查询、仅管线，最后回退到基础设备。每次只尝试物理设备声明支持的组合。内存耗尽或设备丢失时直接返回错误。原生模块独立校验 AS 入口、TraceRays 限制和间接派发入口，保留仍可用的能力。间接派发要求管线、对应特性位和入口全部可用。

`genesis_tests --filter vulkan_rt_negotiation` 模拟创建设备和加载入口，检查扩展、特性链和同步阶段。用 `python3 tools/test_rhi_matrix.py --out /tmp/genesis-rhi` 核对真实后端。M4 Max 上的 MoltenVK 仅能验证 Vulkan 的计算回退。原生查询的 GPU 构建、压缩和更新测试需要支持对应能力的驱动。

#### 仅启用 Ray Query 的实机验收

编译 `genesis_editor` 和 `genesis_tests` 后，在支持 Vulkan Ray Query 的机器上执行

```sh
python3 tools/test_rhi_matrix.py --require-vulkan-query-only --out /tmp/genesis-query-only
```

脚本为子进程设置 `GENESIS_VK_QUERY_ONLY=1`。即使显卡同时支持两条路径，逻辑设备也不请求 TraceRays 和间接派发。物理探测结果保持原样。RHI 报告的 `vulkan_rt.query_only_requested` 标记该模式，主动关闭的可用能力显示为 `not_enabled`。

严格验收要求 Profiler 的 12 帧全部执行 `inline_query`，并运行 Vulkan Hybrid GPU 测试，检查实际像素、加速结构压缩与更新，以及管线专用入口的拒绝行为。缺少扩展、回退到计算 BVH 或跳过原生测试都会返回非零退出码。常规四后端验证仍然接受正确的回退。

## 当前能力边界

- OMM、SER、CLAS 预留了公共描述或能力位，尚无可执行的平台实现。
- Hybrid 的 GBuffer 使用索引绘制。场景的 [Mesh / Task Shader](P16_MESH_SHADER.md) 和[独立计算队列](P17_ASYNC_COMPUTE.md) 分别验收。VRS、虚拟纹理和 ReSTIR 未纳入 Hybrid 验收。
- 当前示例覆盖同网格多实例、独立材质及非均匀缩放。异构多网格 ECS 自动同步、蒙皮顶点驱动的 BLAS refit、连续高频变换的帧间流水化仍待集成。
- 光照基于一次反射和一次漫反射采样。画面通过不代表功耗、性能或所有显卡驱动均已验证。

## 开发与复测

`python3 scripts/build_inline_query.py` 从同一 GLSL 光照源码生成原生 SPIR-V 和 MSL 2.4。可移植变体由 `scripts/build_shaders.py` 生成。日常编译使用提交的着色器。修改内核后须同时更新两组产物。

`genesis_hybrid_bake --verify assets/models/DamagedHelmet.glb helmet.gshyb` 将 glTF 网格烘焙为可移植 AS 包，检查导入、TLAS 探针和再导出。完整本机图形验收见 [macOS 验收说明](HYBRID_ACCEPTANCE.md)。
