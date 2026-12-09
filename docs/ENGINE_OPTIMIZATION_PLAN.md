# Genesis Render 代码框架重构、性能优化与新一代可编辑能力设计方案

> **目标分支**：`feat/engine-optimization`（基于 `develop @ d43affa` 独立拉出）  
> **硬件与多后端基线**：Apple Silicon (M4 Max) / Linux x64，同时覆盖 **OpenGL 4.1 / Vulkan 1.2 / Metal (MSL 2.1) / WebGPU (`wgpu-native` v29 & Emscripten HTML5)** 四大渲染后端  
> **AI 协同与运行引擎**：本机 `ttadk` (`LLMBox` / `6.1 sol`)

---

## 一、总体目标与严格不变量契约（Zero-Regression Contract）

本次工程升级遵循**“架构解耦、热路径极致提速、视觉零退化、多后端像素严格对齐、编辑能力跃升”**五大原则：

1. **既有功能 100% 零退化**：
   - 当前已支持的全部 16 个内置场景（`Showcase`、`LuaScene`、`LuaCommandBuffer`、`Physics`、`Game`、`Gaussian`、`Package`、`Animation`、`RayTracing`、`Media`、`ResultGlb`、`FrameGraph`、`WebGPUShowcase`、`Empty`、`Animation3D`、`Particles`）行为与视觉效果完全保持不变；
   - 原有 268+ 项 CPU/GPU 单元测试、PBR（Cook-Torrance / Subsurface / Cloth / Blinn-Phong / Unlit）、IBL 预积分烘焙、glTF/GLB/FBX/OBJ 导入、Lua 5.4 / V8 JS 双脚本绑定、骨骼动画树/状态机/`BlendSpace1D`/物理 Ragdoll、确定性 3D 粒子、GPU Compute 光线追踪、FFmpeg 进程内音视频编解码全部无损保留。
2. **优化前后像素级一致 & 四后端严格对齐**：
   - **同后端前后对比（Before vs. After）**：在固定时间步（`--fixed-dt 1/60`）下，优化后渲染输出与优化前黄金基准图（Golden Images）保持像素级一致；
   - **跨后端横向对比（Cross-Backend Parity）**：OpenGL、Vulkan、Metal、WebGPU 四大后端对同一场景、同一帧、同一新特性的渲染结果，在裁剪空间深度（`[-1,1]` vs `[0,1]`）、纹理坐标行序（`row0_top`）、sRGB/Linear 转换与色调映射上严格对齐（`genesis_tests` 跨后端逐像素均值误差 `< 1.0 / 255`）。
3. **新一代可编辑能力闭环**：
   - **AI Native 对话式场景生成工作台（`--scene ai_studio`）**：深度结合本机 `ttadk` 的 `llmbox / 6.1 sol` 大模型服务，在引擎内提供非阻塞对话式 UI，输入自然语言描述即可生成完整的 `.scene.json` 场景资产文件（含几何体/GLB 模型、PBR/SSS/Cloth 材质、多光源、相机控制器、刚体物理、3D 粒子特效与动态脚本）并立即热加载渲染；
   - **可视化拖拽式渲染流水线 Graph 编辑器（`--scene graph_studio`）**：将渲染管线升级为数据驱动的节点有向无环图（DAG），支持从组件面板拖拽（Drag & Drop）节点到画布、拖拽引脚（Pin）建立贝塞尔连线、实时拓扑编译到底层 `FrameGraph` 并在四大后端同步渲染输出画面。

---

## 二、现状代码深度审计与性能瓶颈定位

通过对当前最新代码库（`src/genesis/*`）的全链路逐模块剖析，定位出 **3 项核心代码框架耦合痛点** 与 **8 项高频热路径性能瓶颈**：

### 2.1 代码框架与模块化痛点

| 编号 | 模块位置 | 现状架构问题 | 重构目标 |
|---|---|---|---|
| **A1** | `renderer/render_system_frame.cpp` (1875 行) | `FrameExecutor` 将场景收集、RHI 状态提交、2D/3D 合批器以及 v6 固定开关式的 `FrameGraph` 构建逻辑硬编码在同一超大编译单元中；`FrameGraph` 路径只能通过 `fg_shadows/fg_ssao/fg_bloom` 三个布尔值控制固定拓扑，无法由外部节点图数据驱动编排。 | 抽离可编程数据驱动的 **`RenderPipelineGraph`** 模块（`renderer/pipeline_graph.hpp/.cpp`），支持任意 DAG 节点拓扑编译为 `FrameGraph` Pass 链，同时 100% 保留原有 `Forward` 与默认 `FrameGraph` 路径。 |
| **A2** | `scene/scene_loader.hpp/.cpp` | 仅支持单向 JSON 读取（无 `saveToText`/`saveToFile` 导出能力），且缺失对 v7 `ParticleEmitterComponent`（含预设、颜色/尺寸曲线、湍流、碰撞）、`FrameGraph`/阴影参数等新特性的资产化描述与 Schema 校验。 | 升级为双向完整的 **`SceneAsset` 序列化与校验体系（Schema v2）**，打通“编辑器修改 ↔ 磁盘 JSON 资产 ↔ AI 生成资产 ↔ 运行时 ECS 世界”双向闭环。 |
| **A3** | 引擎服务层缺失 `ai/` | 缺乏异步后台任务与本机 AI 模型网关客户端抽象；若在 UI 回调中同步请求大模型将直接阻塞渲染线程导致掉帧假死。 | 新增 **`src/genesis/ai/`** 模块（`LlmClient` + `AiSceneGenerator`），使用工作线程异步通信，原生对接本机 `ttadk` (`llmbox` / `6.1 sol`) 并提供结构化资产校验与离线兜底能力。 |

### 2.2 CPU / GPU 热路径性能瓶颈清单

| 编号 | 瓶颈位置 | 根因剖析（Per-Frame / Per-Vertex / Per-Particle 开销） | 优化策略与数学等价性保证 |
|---|---|---|---|
| **P1** | `ModelData::flattenNodes()`<br>`render_system_frame.cpp:393`<br>`resource_types.cpp:143` | **每帧、每个可见实体**在 `appendEntityItems` 中都会调用 `mc.model->flattenNodes()`，在堆上反复分配 `std::vector<StackEntry>`、`std::vector<PlacedMesh>` 并深拷贝 `std::string node_name`，对不可变的模型节点树重复执行栈式 DFS 与 `4x4` 矩阵连乘。 | 在 `ModelData` 中引入惰性缓存 `flattenedNodes() const`（返回 `const std::vector<PlacedMesh>&`），导入后仅计算一次，后续每帧每实体 **O(1) 零拷贝、零堆分配**；提供 `invalidateNodeCache()` 应对罕见动态修改。数学结果逐位一致。 |
| **P2** | `SkeletonSystem` & `skinMesh()`<br>`animation/skeleton.cpp:13-183` | 1) **无姿态脏检测**：角色静止或暂停时仍每帧对数千顶点重跑 CPU 蒙皮；<br>2) **`evaluateGlobals` 堆分配与递归**：每帧构造 `std::vector<uint8_t>` 与 `std::function` 递归闭包，且缺失父节点时做 `O(N²)` 扫描；<br>3) **`skinMesh` 算力浪费**：每次 `out = mesh.vertices` 拷贝整块 88 字节顶点数组（含不变的 UV/Joints/Weights）；每个顶点分配 3 个 `float[16]`，且对完全相同的 `normal_palette[joint] * weight` 重复累加了两遍（`normal_data` 与 `tangent_data`）。 | 1) 初始化时预计算拓扑排序序列 `topo_order` 与解析后的 `parent_indices`，`evaluateGlobals` 变为纯线性无分配单次遍历；<br>2) 引入局部姿态 bitwise/epsilon 脏检测（`last_local_poses`）与复用的 `palette_scratch` 缓冲；<br>3) 重写 `skinMesh`：仅在首次分配时拷贝固定顶点属性，内层循环合并法线/切线共享的线性混合法线矩阵计算，消除重复的 `16x4` 乘加与堆分配。**保持完全一致的线性混合矩阵归一化公式，像素输出 100% 不变**，CPU 蒙皮吞吐提升 **2.5x–4.0x**。 |
| **P3** | `FrameExecutor` 状态排序与持久缓冲复用<br>`render_system_frame.cpp:377, 509-660` | 1) 不透明队列仅按浮点 `depth` 排序，相同材质/相同 Mesh 的实例交错时频繁切换 Pipeline 与 VB/IB；<br>2) `drawMeshItem` 未追踪已绑定的 `RHIBuffer*`（VB/IB），连续同网格实例重复下发绑定指令；<br>3) `FrameExecutor` 每帧栈上新建并销毁 `view_opaque_`、`vertices_`、`indices_`、`segments_` 及 `drawTransparentScene` 的 `entries`，引发每帧数十次堆重分配。 | 1) 不透明项采用 `(pipeline_state_bucket, material_index, mesh_ptr, quantized_depth)` 复合排序键，兼顾状态合批与近到远 Early-Z（深度缓冲严格等价，透明项保持严格远到近精确排序）；<br>2) 在 `FrameExecutor` 中缓存当前 Pass 已绑定的 VB/offset 与 IB/type，跨 Pass 自动失效重置；<br>3) 将临时动态数组提升至 `RenderSystem` 持久草稿池（Scratch Buffers），跨帧复用 `capacity()` 实现稳态帧 **零堆分配**。 |
| **P4** | 粒子渲染循环哈希查找<br>`render_system_frame.cpp:567-640` | `drawParticle()` 对**每一颗存活粒子**都会构造 `GpuTexture`（含 `std::string`）并调用 `textures().acquirePath(...)` 查哈希表，1400 颗粒子每帧产生 1400 次冗余字符串构造与字典查找；且每颗粒子排序距离重复计算。 | 在 `drawTransparentScene` 的发射器外层循环**一次性解析**该发射器的 `RHITexture*`、`RHISampler*` 与 `BlendPreset`，直接写入排序条目 `Entry`；渲染阶段零字符串操作、零哈希查找。 |
| **P5** | `TransformSystem` 层级排序<br>`ecs/systems.cpp:27-76` | 每一帧对所有实体重新爬父链计算 `world.depth(e)`，构造 `std::vector<Entry>` 并做 `O(N log N)` `std::stable_sort`。 | 在 `ECS::World` 维护 `hierarchyRevision()`（仅在实体创建/销毁、`setParent`、Transform 增删时递增）；`TransformSystem` 缓存拓扑有序实体列表，稳态帧直接 **O(N) 顺序扫描，零排序、零分配**。 |
| **P6** | `PhysicsSystem` 查找与粒子碰撞扫掠<br>`physics/physics.cpp:94, sweepSphere` | `findBody()` 为 `O(N)` 线性查找；`sweepSphere()`（粒子开启碰撞时每帧每颗粒子调用！）未做包围盒粗筛，对远处碰撞体仍进入精确窄相几何计算。 | 1) 增加 `entity_to_body_` 稀疏映射表，将 `findBody()` 降至 **O(1)**；<br>2) 为碰撞体预计算世界空间 AABB，在 `sweepSphere()` 入口增加移动球体线段包围盒 `swept_aabb` 快速相交粗筛（Broadphase Reject），数学上 100% 保守无漏检，大幅降低千级碰撞粒子 CPU 耗时。 |
| **P7** | `PipelineCache` 键哈希 & `FrameGraph` 节点池<br>`pipeline_cache.cpp:12`<br>`framegraph.cpp:215` | 1) `PipelineKey::hash()` 直接混入 `const char*` 指针地址而非字符串内容，若动态管线图传入非同一字面量地址的相同 shader 名称会重复编译 PSO；<br>2) `FrameGraph::reset()` 每帧销毁并重新 `make_unique` 所有 `Resource`、`Pass`、`PassBuilder` 对象。 | 1) `PipelineKey` 改为基于 Shader 名称字符串内容的 FNV-1a 哈希并配套精确相等比较，杜绝重复 PSO 编译与哈希碰撞；<br>2) `FrameGraph` 内部改用连续对象池复用 `Resource` / `Pass` / `PassBuilder` 容量，使每帧动态构图编译接近零堆分配。 |
| **P8** | 模型重复磁盘加载 & 编码器容错<br>`resource/resource_io.cpp:290`<br>`api/encoder_decoder_api.cpp:535` | 1) `ResourceIO::loadModel()` 无缓存，同一 `.glb/.gltf/.fbx` 被预览窗与多个场景实体加载时重复读取磁盘、解码 2K 贴图与计算切线；<br>2) macOS `h264_videotoolbox` 在无硬件会话权限或硬件繁忙时未启用 `allow_sw=1` 及自动回退 `libx264`。 | 1) 引入带**文件元数据与头尾内容指纹校验** `(path, size, mtime_ns, content_hash)` 的只读 `ModelData` 共享缓存：文件未变时毫秒级零 IO 命中，文件原地覆写时立即精准失效重读；<br>2) 为 `h264_videotoolbox` 启用 `allow_sw=1` 并在硬件打开失败时无缝降级至软件编码器 `libx264`。 |

---

## 三、扩展能力一：AI Native 对话式场景生成架构设计（结合本机 `ttadk` / `llmbox 6.1 sol`）

### 3.1 架构分层与本机 `ttadk` / `llmbox 6.1 sol` 对接方案

新增模块 `src/genesis/ai/`：
- **`AiModelConfig` & `LlmClient`（`ai/llm_client.hpp/.cpp`）**：
  1. **本机凭证与网关自动探测**：
     - 优先读取显式环境变量（`GENESIS_LLM_BASE_URL` / `GENESIS_LLM_API_KEY` / `GENESIS_LLM_MODEL` / `TTADK_LLMBOX_URL`）；
     - 自动对接本机 `ttadk` 生态：支持本地运行的 `ttadk model-gateway` 代理，或通过 `ttadk auth token sso --format json` / `~/.ttadk/auth.json` (`BYTEDANCE_SSO_TOKEN`) 获取 SSO Bearer Token，并附带标准请求头 `Authorization: Bearer <token>` 与 `x-source: ttadk`；
     - 按优先级自动探测可达的 `LLMBox` 域名（`https://llmbox.bytedance.net`、`https://llmbox-global.byteintl.net`、`https://llmbox.tiktok-row.net`）。
  2. **`6.1 sol` 模型自动锁定与双协议自适应**：
     - 调用 `GET /v1/models` 拉取本机授权模型列表，自动优先匹配包含 `6.1` 与 `sol` 的模型 ID（如 `gpt-6.1-sol` / `gpt-6.1-sol-high` / `llmbox/gpt-6.1-sol`），同时在 UI 下拉框中展示全部可用模型供一键切换；
     - 请求发送支持 OpenAI **`POST /v1/chat/completions`** 与 Codex Wire API **`POST /v1/responses`** 双协议自动回退（若目标模型仅支持 `/v1/responses` 则无缝切换）。
  3. **高可靠双模保障（Online LLMBox 6.1 Sol + Offline Semantic Synthesizer）**：
     - 当本机内网与 SSO 凭证就绪时，走真实的 `llmbox / 6.1 sol` 生成复杂创意场景；
     - 当处于离线/无网 CI 测试环境或用户主动切换离线模式时，内置的确定性语义场景合成器（Semantic Scene Synthesizer）能够解析中英文自然语言提示词（主题、材质风格、光照氛围、物理刚体、粒子特效、内置 GLB 模型等），输出 100% 符合同一 Schema v2 的完整 `.scene.json` 资产文件。

### 3.2 完整场景资产格式（Genesis Scene Asset Schema v2）

升级后的 `src/genesis/scene/scene_loader.hpp/.cpp` 支持完整的双向读写（`loadFromFile` / `loadFromText` / `saveToText` / `saveToFile` / `validateSceneJson`），一份生成的 `.scene.json` 资产完整涵盖：
- **`metadata`**：标题、自然语言 Prompt、生成模型标识（如 `llmbox/gpt-6.1-sol`）、生成时间戳；
- **`render`**：`tonemap` (`aces`/`reinhard`/`none`)、`shading`、`exposure`、`gamma`、`saturation`、`vignette`、`framegraph` 开关、`shadows_enabled`、`ssao`、`bloom` 参数、环境光与天空盒色调；
- **`environment`**：HDR 全景图路径（如 `textures/sky_equirect.hdr`）或程序化 IBL 烘焙参数、环境强度与旋转角；
- **`physics`**：重力向量、子步长、求解器迭代次数；
- **`materials[]`**：支持 `cook_torrance`、`subsurface`（次表面散射颜色/厚度）、`cloth`（丝绒光泽/粗糙度）、`blinn_phong`、`unlit` 及 `opaque`/`transparent`/`additive` 混合模式与贴图槽位；
- **`entities[]`**：
  - `transform`（`position`、`euler`/`rotation`、`scale`）与父子层级 `parent`；
  - `mesh`：内置参数化几何体（`plane`、`box`、`sphere`、`torus`、`capsule`、`cylinder`）或项目真实 3D 模型资产（`models/DamagedHelmet.glb`、`models/Duck.glb`、`models/result.glb`、`models/genesis_humanoid.glb` 等）；
  - `components`：`camera` + `controller`（Orbit/Fly）、`light`（Directional/Point/Spot）、`rigidbody` + `collider` + `hinge`、`particle_emitter`（支持 `Fountain`/`Fire`/`Smoke`/`Sparks`/`Snow`/`Magic` 预设及全量覆盖参数）、`text`（3D/2D SDF 文本标签）、`script`（内联 Lua 动画脚本，如自转、悬浮、环绕运动！）。

### 3.3 专属新场景与对话编辑 UI（`SceneKind::AiSceneStudio` / `--scene ai_studio`）

- 新增专属场景 **`AI Native Scene Studio`**（CLI：`--scene ai_studio`，菜单栏：`Scene -> AI Native Scene Studio (LLMBox 6.1 Sol)`）；
- 专属交互窗口 **`AI Scene Studio (LLMBox 6.1 Sol)`**：
  - **顶部连接栏**：显示当前模型网关状态（Connected / Offline Fallback）、端点 URL、当前模型（默认 `gpt-6.1-sol`）、`Refresh Models` 按钮与“在当前场景上增量修改 vs 全新生成”开关；
  - **多轮对话消息流（Chat History）**：气泡式展示用户输入与 AI 助手回复（附生成耗时、实体数、材质数、保存路径）；
  - **快捷创意灵感预设按钮**（一键填入或直接发送，如“赛博朋克霓虹街道与悬浮头盔展台”、“篝火晚会：火焰烟雾粒子与环绕石阵”、“物理多米诺高塔与金属弹球碰撞场”、“丝绒与翡翠次表面材质艺术长廊”）；
  - **异步进度指示器**：后台线程请求期间主视口保持 60 FPS 流畅交互，生成完成后自动落盘至 `assets/scenes/ai_generated/*.scene.json`，校验通过后自动热加载进当前 3D 视口渲染；
  - **已生成资产库面板（Generated Asset Browser）**：列出 `assets/scenes/ai_generated/` 下所有历史场景资产文件，支持一键切换加载、导出当前场景或查看/编辑底层 JSON 源码。

---

## 四、扩展能力二：可视化拖拽式 Graph 流水线编辑器架构设计

### 4.1 引擎级数据驱动管线图（`Render::PipelineGraph`）

新增核心模块 `src/genesis/renderer/pipeline_graph.hpp/.cpp`：
- **核心模型**：
  - **节点（`GraphNode`）**：拥有唯一 `id`、类型 `GraphNodeKind`、标题、画布坐标 `(pos_x, pos_y)`、`enabled` 开关、输入引脚列表 `inputs[]`、输出引脚列表 `outputs[]` 及类型化参数包 `params`；
  - **引脚与类型系统（`PinKind`）**：
    - `ShadowData`（橙色：方向光阴影贴图与矩阵数据）
    - `SceneColor`（蓝色：HDR/LDR 颜色纹理流）
    - `SceneDepth`（紫色：硬件深度纹理流）
    - `MaskAO`（青色：单通道环境光遮蔽/遮罩流）
  - **有向连线（`GraphLink`）**：连接 `from_node:from_pin -> to_node:to_pin`，自动校验端口类型兼容性并防止单输入口重复多连或成环（DAG Cycle Detection）。
- **内置可拖拽组件 / 节点库（12 种功能节点，覆盖完整渲染流水线）**：
  1. **`Directional Shadow Pass`**（源节点：渲染平行光 PCF 深度阴影贴图，可调分辨率、`bias`、`normal_bias`、`pcf_radius`、`strength`）
  2. **`Scene Geometry Pass`**（核心渲染节点：接收可选 `ShadowData`，输出 `SceneColor (HDR)` + `SceneDepth`，可开关天空盒、透明粒子、3D 文本与线框模式）
  3. **`SSAO Pass`**（屏幕空间环境光遮蔽节点：读取 `SceneDepth`，经双边可分离模糊输出 `MaskAO`，可调 `radius`、`intensity`、`bias`、`power`）
  4. **`Bloom Pass`**（软膝泛光节点：读取 `SceneColor`，高亮提取 + 可分离高斯模糊输出泛光流，可调 `threshold`、`knee`、`intensity`、`blur_radius`）
  5. **`HDR Composite & Tonemap`**（多路合成节点：融合 `SceneColor` + 可选 `MaskAO` + 可选 `Bloom`，执行曝光与 ACES/Reinhard 色调映射）
  6. **`Gaussian Blur Filter`**（后处理模糊节点：可调模糊半径与混合强度）
  7. **`Sobel Edge Outline`**（风格化边缘描边节点：可调边缘阈值/强度与自定义描边颜色 `tint`）
  8. **`Chromatic Aberration`**（镜头色散特效节点：可调径向色差偏移量）
  9. **`Stylized FX (Pixelate / Posterize / Scanline)`**（复古像素化/色调分离/扫描线节点，可切换子模式与粒度）
  10. **`Color Grading (Tint / Sepia / Vignette / Saturation)`**（调色台节点：饱和度、暗角、冷暖染色、复古棕调、反色/灰度）
  11. **`Blend / Split Compare`**（双路图像对比与混合节点：接收 `Input A` 与 `Input B`，支持 `Split Wipe` 左右分屏滑动对比、`Lerp Mix`、`Additive` 叠加！）
  12. **`Viewport Output`**（终端呈现节点：将接入的图像流输出到屏幕交换链/截图目标，同时任意中间节点均可一键设为 `Preview Pin` 直接检视中间缓冲结果！）。
- **编译与执行流程**：
  - 当用户拖拽节点、增删连线或调节节点参数时，`PipelineGraph::compile()` 执行反向可达性剪枝（从 `Viewport Output` 或当前 `Inspected Node` 反向遍历，未连接的孤立节点自动标记为 `Culled` 不消耗 GPU 算力）与拓扑排序；
  - 在 `RenderSystem` 中将编译后的节点序列直接翻译为底层 `FrameGraph::FrameGraph` 的 `Pass` 与池化瞬态 `RenderTexture` 链，在 **OpenGL / Vulkan / Metal / WebGPU** 四大后端上采用同一套跨平台着色器与纹理翻转规则实时绘制！

### 4.2 专属新场景与交互式拖拽画布 UI（`SceneKind::GraphStudio` / `--scene graph_studio`）

- 新增专属场景 **`Visual Pipeline Graph Studio`**（CLI：`--scene graph_studio`，菜单栏：`Scene -> Visual Pipeline Graph Studio`）：
  - 3D 视口内布置高对比度材质球阵、精细 PBR 头盔模型、发光几何体、动态点光源与 3D 粒子喷泉，最大化展现阴影、SSAO、Bloom、边缘描边、色散、分屏对比等每一类流水线节点的实时视觉变化！
- 专属交互编辑器 **`Visual Pipeline Graph Editor`**：
  - **左侧：可拖拽组件/节点箱（Component Palette）**：按 `Sources`、`Lighting & Post`、`Stylized Filters`、`Compositing` 分类，支持**鼠标按住直接拖拽（ImGui Drag & Drop）到右侧画布任意位置生成节点**，也支持点击快速添加；
  - **中央/底部：交互式 2D 网格节点画布（Interactive Node Canvas）**：
    - 无限平移网格背景（中键/右键拖拽画布）、彩色分类节点标题栏、活跃/被裁剪（Culled）节点视觉高亮区分；
    - **拖拽式端口连线**：鼠标从任意输出圆点（Output Pin）按住拖出动态三次贝塞尔曲线，吸附到类型兼容的输入圆点（Input Pin）松开即完成连线；右键点击引脚或连线即可断开；
    - **节点内联微调与单节点预览（Solo Preview）**：节点卡片上可直接调节核心滑块，点击节点标题栏的 `Eye` 预览开关可立即在主视口单独查看该节点当前的中间输出画面；
  - **顶部工具栏与预设模板**：一键切换多套经典管线预设（`PBR Full Cinematic`、`Stylized Toon Edge Split-Compare`、`Cyberpunk Chromatic Glow`、`Minimal Forward`），支持导出/加载 `.graph.json` 管线资产文件，并实时显示拓扑编译耗时、活跃 Pass 数与被裁剪节点数。

---

## 五、分阶段实施与全量自测验收计划

1. **阶段一（架构重构与性能优化）**：
   - 落地 P1–P8 全部性能优化与编码器容错改进；
   - 运行全套既有单元测试（268+ 项）+ 新增性能与等价性回归测试；
   - 在四大后端（OpenGL / Vulkan / Metal / WebGPU）采集优化后截图，与优化前 `build/baseline_golden/` 16 张基准图做逐像素对比，记录精确的性能提升倍率与像素误差数据。
2. **阶段二（AI Native 场景生成工作台）**：
   - 实现 `SceneAsset` 双向读写与粒子/运动扩展、实现 `ai/llm_client` 与 `ai/ai_scene_generator`（对接本机 `ttadk` `llmbox / 6.1 sol`）；
   - 构建 `SceneKind::AiSceneStudio` 新场景与对话窗口 UI；
   - 编写单元测试 + 本地完整模拟 `LLMBox 6.1 sol` HTTP 网关端到端联调测试 + 多后端渲染截图校验。
3. **阶段三（可视化拖拽式 Graph 流水线编辑器）**：
   - 实现引擎级 `Render::PipelineGraph` 编译器与执行器；
   - 构建 `SceneKind::GraphStudio` 新场景与支持 Drag & Drop 组件上画布 + 贝塞尔连线的可视化节点图编辑器 UI；
   - 编写拓扑编译/环路检测/无用节点裁剪单元测试 + 多套流水线在 OpenGL / Vulkan / Metal / WebGPU 四后端下的渲染一致性测试与实机高清截图验收。
4. **阶段四（全量回归与交付整理）**：
   - 执行 `genesis_tests` 全后端硬件校验（`MTL_DEBUG_LAYER=1` + `GENESIS_VALIDATION=1`）、`genesis_demo --selftest`（覆盖全部 18 个场景与全部新老面板）；
   - 更新 `README.md`、`ARCHITECTURE.md` 及完整的测试验收报告 `docs/OPTIMIZATION_AND_V8_REPORT.md`。
