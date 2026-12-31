# Genesis Standalone Editor (`editor/`) 架构与使用手册

`Genesis Editor`（可执行文件 `build/bin/genesis_editor`）是基于最新 `develop` 分支公共 API 构建的 **Godot 4 风格独立 3D / 2D / VFX 场景与资产包编辑器**。

顶部 **AI Game Studio** 支持离线建游戏和通过模型改玩法。**Game Center** 是独立的本地游戏库。窗口较窄时，在 `Scene` 菜单也能打开这两个工作区。[完整操作与验收](GAME_STUDIO.md)。底部 `AI Copilot` 用于生成场景和模型，`Game` 用于试玩。

---

## 一、核心架构原则

### 1. 严格物理隔离与单向依赖
- 全部编辑器代码独立存放在仓库根目录 [`editor/`](../editor/) 下，划分为三层：
  - **`editor/core/`**：`EditorMetaComponent`（稳定 64-bit UID、节点分类、递归显隐/锁定、2D 画布变换、参数化轨迹）、有序多选集 `SelectionManager`、混合事务型 `UndoRedoManager`、ECS 组件动态注册表 `ComponentRegistry` 与预设场景构建器 `SceneTemplates`。
  - **`editor/bridge/`**：100% 单源桥接层——`AssetPipelineBridge`（直连 `engine.assets()`）、`SceneIoBridge`（直连 `Genesis::Scene::saveToText / loadFromText` Schema v2 + 顶层 `"editor"` 元数据块）、`PackageExporter`（2D+3D 混合场景一键导出标准 `GENPKG01` `.gpkg` 与反向重导入编辑）。
  - **`editor/ui/`**：Godot 4 Modern 深色圆角主题与自绘抗锯齿矢量图标库、`SceneTreeDock`、`InspectorDock`、`FileSystemImportDock`、离屏 `HDR -> ACES Tonemap -> LDR` `Viewport3D` + 94px 恒定屏幕尺寸 `Gizmo3D`、带像素标尺的 `Viewport2D`、`PipelineGraph` 可视化工作区与底部 5 合 1 工具栏（`VFX Timeline` / `Output` / `History` / `Debugger` / `AI Copilot`）。
- **零引擎污染**：`src/genesis/` 不包含任何编辑器面板或私有格式逻辑，`GenesisEditor` 单向链接 `GenesisEngine`。

### 2. 100% 单源复用 `develop` 基础设施（零重复造轮子）
| 子系统 | 编辑器复用接口 | 能力表现 |
|---|---|---|
| 资产管线与 VFS | `engine.assets()` (`Assets::AssetPipeline`) | `res://` 虚拟路径浏览、`compatibleImportTypesForPath` + `importParamSchema` 动态驱动 `Import` 面板、`<file>.import` 侧车读写、纳秒级 `mtime` 实时热重载、OS 外部文件拖入（`engine.input().droppedFiles()`）自动导入 |
| 场景序列化 | `Genesis::Scene::saveToText / loadFromText` | 废除私有场景 JSON 方言，直接使用引擎原生 Schema v2 `.scene.json`；编辑器专属元数据（UID、锁、2D 画布信息、参数化轨迹）保存在顶层 `"editor"` 扩展字段，运行时自动忽略，重回编辑器 100% 无损恢复 |
| 渲染管线图 | `engine.render().pipelineGraph()` | 在 `Pipeline` 编辑运行时渲染图、查看本帧各 Pass 的附件，在 `Game` 查看场景相机的最终合成 |
| AI 场景生成 | `Genesis::AI::AiSceneGenerator` | 底部 `AI Copilot` 面板后台异步生成或增量微调当前场景，自动接入 TTADK `llmbox/gpt-6.1-sol` 并在离线环境自动回退内置确定性语义合成器 |

---

## 二、核心功能矩阵

1. **左侧 `Scene` 层级树**：
   - 支持分类创建 **22 种 3D / 2D / 环境 / 音频节点**（含响应式 `UILayout` 与 `UIWidget` 节点预设）；
   - 支持拖拽改父级（内置 `wouldCreateHierarchyCycle` 祖先环路拦截，并自动换算保持世界坐标 `Transform` 不跳变）；
   - 每行最右侧对齐 **`[眼睛 visible]`（树级递归显隐传播）** 与 **`[锁 locked]`（防误选/防拖拽锁定）** 开关；
   - 支持搜索过滤、`F2` 内联重命名、`Cmd/Ctrl+D` 深拷贝（自动克隆独立材质实例）。
2. **右侧全动态 `Inspector` 属性检查器**：
   - 除固定的 `Transform` 外，注册表支持 **25 种可动态增删的 ECS 组件**（弹窗按分类聚合并支持按 ID / 名称搜索）；
   - [序列帧与视频](VIDEO_SPRITE.md)：在 `2D & UI` 下添加 `Sprite / Sequence Animation` 或 `Video Player`，从 `FileSystem` 拖入清单或视频。`Initial Frame` 会保存，`Seek Frame` 回车只定位预览。视频可在播放中切换 `Audio`、调整 `Volume`、`Bus` 和解码输出最长边；`Apply Import Defaults` 显式复制导入预设。序列帧可继承清单时长、循环或改用统一 FPS；
   - 场景树眼睛和媒体组件自身 `Visible` 分开保存。父级隐藏时媒体不绘制、视频不再送出声音；恢复父级后，组件本地开关仍生效。取消 `Screen Space (2D)` 后，`3D` 和 `Game` 分别按自己的相机绘制世界空间内容；
   - 底部 **`+ Add Component...`** 分类搜索弹窗动态挂载任意缺失组件；
   - **每个非 `Transform` 组件折叠栏最右侧均提供红色 `[X]` 直接移除按钮**，移除与新增均通过单组件 JSON 快照推入 `UndoRedoManager`，`Cmd+Z` / `Cmd+Y` 100% 无损恢复；
   - **独立材质与 5 槽贴图编辑**：新建或复制几何体自动创建专属材质实例（杜绝共享默认材质连带污染），支持 `Lit / Subsurface / Cloth / Unlit` 着色模型及 **BaseColor / MetallicRoughness / Normal / Occlusion / Emissive** 5 大纹理槽位的下拉选择、从 `FileSystem` 拖拽赋图与 `[X]` 清空；
   - 将 .ktx2 拖到 **Material Texture Maps** 的纹理槽，可查看实际 GPU 格式、mip 层数和纹理数据量。**Pipeline → RHI** 显示设备可用的 ASTC、ETC2 或 RGBA8 回退路径。参见 [Texture Lab 画质与内存对照](M21_COMPRESSED_TEXTURES.md)。
   - 在 **MeshInstance3D → Material → Advanced PBR** 调节清漆、透射、折射率、厚度与拉丝方向。参见[材质对照场景和验收步骤](M12_MATERIALS.md)。
   - 将含形变动画的 GLB 拖到 **Model Asset**。在 **MeshInstance3D → Morph Targets** 观察实时权重，在 **AnimationPlayer → Clip** 切换动画。原始模型材质默认保留，点 **Override all slots** 才会用首个子网格的材质副本覆盖全部子网格。Lit 材质的 **Material Texture Maps → Physical Maps** 提供四个扩展贴图槽。参见 [Iris 形变和压缩对照](M13_GLTF.md)。
   - 编辑表面效果时，在 **MeshInstance3D → Open Material Graph** 打开底部材质节点面板。选 **Rim glow** 可从边缘发光开始，取消 **Enabled** 对比原材质。点击节点后勾选 **Preview node**，在模型表面查看它的 RGB 输出。点 **Pass details** 查看着色模式来源、每个通道的使用情况和 Bloom 连接。共享材质会同步改变所有引用它的网格，单独修改前点 **Make Unique**。参见 [材质节点、公式和示例](M14_MATERIAL_GRAPH.md)。
   - **6 种程序化基础几何体**：完整支持 `Box / Sphere / Cylinder / Capsule / Plane / Torus` 创建、实时切换、序列化与 `.gpkg` 导出。
3. **中央六工作区（`3D | 2D | Pipeline | Game | AI Game Studio | Game Center`）**：
   - **`3D`**：独立 `EditorCamera3D`（绝不覆盖场景内 `Camera3D` 实体位姿），离屏 `RGBA16F HDR -> ACES Tonemap -> RGBA8 LDR` 双缓冲渲染，94px 屏幕恒定像素尺寸平移/旋转/缩放 Gizmo（含双轴平面柄、Ctrl 步进吸附、Esc 取消回滚），相机视锥/点光球/聚光锥/粒子发射器形状辅助线框，右上角可点击 XYZ 方向标；
   - **`2D`**：带顶部/左侧像素标尺与 `1280×720` 设计安全框的独立 2D 画布，支持 `Node2D / Sprite2D / Label2D / ColorRect2D` 框选与 2D 平移/旋转/缩放手柄。屏幕空间媒体复用上次提交的预览纹理，直接编辑组件的位置、角度和宽度。最终效果以目标分辨率的 `Game` 为准；
   - [2D 关卡](WORLD_2D.md)支持 `TileMap`、`Camera2D` 和 `Physics2D`。选中地图后按住 Shift 拖动绘制，按住 Alt 拖动擦除，Esc 取消当前笔画。相机框标出 16:9 参考范围，实际画面跟随 Game 视口宽高比。
   - [UI 布局、控件与 Prefab](UI_AND_PREFAB.md)支持在 `2D` 视口实时预览锚点、Flex/Grid 容器与裁剪滚动，在 Scene 树右键将子树保存为 `.prefab.json`，支持实例覆盖、写回（`Apply to Prefab`）、还原（`Revert`）、解包（`Unpack`）及从 FileSystem 双击/拖入实例化。
   - **`Pipeline`** 提供渲染路径选择、节点连线和逐 Pass 附件预览，操作见下表。
   - **`Game`**：预览场景主 `Camera3D`、`Camera2D` 世界层和屏幕 HUD。含 2D 世界组件的场景在离开 `Game` 时暂停模拟。
   - **`AI Game Studio`**：`Local templates` 用 `Apply prompt` 预览参数、`Create & Play` 创建或 `Update & Play` 调参。`Game Agent` 用 `Generate & Test` 生成和测试 Lua、场景与素材，在审阅截图和差异后 `Apply & Play` 或 `Discard draft`，支持继续对话和最近一次更新回退。已有标准工程可用 `Verify & Cover` 离线试玩并更新封面。
   - **`Game Center`**：浏览 `~/GenesisGames`、内置包和最近项目。用 `Folders → Scan` 加入其他目录；点击 `Preview` 试玩，`Continue editing` 重开工程。自动验证包在 `Packages` 中单独列出。扫描不会加载游戏逻辑。
4. **底部 `VFX Timeline` 与一键 `.gpkg` 打包**：
   - 支持 **0 ~ 30s 确定性时间轴 Scrubbing**（固定时间步长 `1/60s` 重建任意时刻 `t` 的全部粒子发射器与参数化轨迹状态）；
   - 点击右上角 **`Export .gpkg`** 即可将 3D + 2D 混合场景（自动将 2D 画布元素烘焙为运行时 `screen_space` 组件、将参数化运动烘焙为 `scripts/editor_motion.lua`、收集全部纹理/HDR/模型/音频并计算 CRC32 + zlib 压缩）导出为标准 `GENPKG01` 单文件包。
   - 原生媒体组件直接导出，避免旧画布再生成一层静态图片。包携带图集、描述符、原视频和可用海报。详见 [Mac 验收](MEDIA_MAC_ACCEPTANCE.md) 与 [编辑器渲染优化](MEDIA_PERFORMANCE.md)。

### 移动端导出

在 **Game Center → Export mobile...** 中，固定内容可以勾选 **Auto trim unused modules**。需要包外素材时保持关闭。构建结果会显示成品体积、原生代码体积和省略的模块。详见 [M2-5](M25_MOBILE_MODULES.md)。

### Pipeline 工作区

在顶部勾选 **Regression**，可在独立 Player 中对已保存场景录制性能和画面基线。点 **Compare** 复测，查看帧耗时、内存变化和差异热力图。也可以直接选择 **Relay Arena** 球场或 **PBR Reference** 标准头盔。详见[自动性能与画面回归](P61_REGRESSION.md)。如需和 Three.js、Filament 对照，请用[跨引擎基准工具](M11_REFERENCE.md)生成浏览器报告。

| Render path | 可配置内容 | 查看画面 |
|---|---|---|
| Forward | 选择内置全屏后处理 | 从列表选择场景颜色、相机深度或最终输出 |
| FrameGraph | 切换阴影、SSAO 与 Bloom | 查看本帧执行的阴影、场景、AO、亮部提取、横纵模糊和合成 |
| Visual graph | 从 `Preset` 载入图，或用 `+ Pass` 搭建节点和分支 | `Thumbnails` 显示节点缩略图，`Pass inspector` 展开实际执行的 Pass |
| Custom buffers | 运行游戏注册的自定义 CommandBuffer | 按缓冲区名称检查绘制后的附件 |

在 **Pipeline → Effect quality** 中切换场景效果档位，查看自动判档原因、上限和上一帧实际参数。选择 **Inherit Player** 可继承移动导出的 **Effect tier**。选择 **Scene (original)** 可保留原始效果设置。**Resolution** 独立管理场景分辨率。详见[设备能力与画质分级](M24_EFFECT_QUALITY.md)。

展开 **Pipeline → Shader pipelines**。**Warm now** 一次性准备当前场景的图形管线。**Prewarm on scene load** 保存到场景，默认关闭，适合有加载画面且首帧创建管线耗时明显的项目。查看 **Last warmup** 的新增数、已缓存数和总耗时，以及 **First frame** 和 **Last frame** 的实际新增数。Editor 还会绘制面板和预览，首帧可能有额外创建。详见[裁剪规则、计时口径和独立 Player 对照](M23_SHADER_PIPELINES.md)。

在 **Visual graph** 中勾选 **Fuse output**，可在最后一次 HDR 合成或线性 FXAA 绘制时完成显示编码。关闭 **Thumbnails**、**Pass inspector** 和 **Solo**，保持场景缩放为 1，观察开关旁的实际路径及下方的后处理绘制次数和纹理开销。详见[输出融合验收](M22_MOBILE_POST.md)。

在 **Visual graph → Preset → Camera effects** 中可以添加水平地面反射、景深、LUT、FXAA 和 sRGB 输出。打开 [Camera Lab 验收示例](M15_CAMERA_EFFECTS.md) 可直接对比默认参数、三档反射步数和两张调色表。

在 **Visual graph → Preset → Material glow** 中可以看到模型、泛光、合成和显示四个环节。材质图在 **Scene Geometry** 绘制每个网格时计算。此处的 Shading 只影响选择 **Renderer Default** 的材质。修改材质的 Emission 后可在 **Game** 查看光晕，见[联合验收](M14_MATERIAL_GRAPH.md#联合验收)。

两张图都支持从任一端口开始拖线。拖动连线中段或已连接的输入端口，可更换来源或去向。右键连线或输入端口可断开，空白处松手或按 Esc 可取消。空白处拖动平移、滚轮缩放，点击 **Fit** 让节点居中。管线图会拒绝类型不兼容和形成环路的连线，保留原连接。

在 Visual graph 中，点击节点标题可编辑参数或启用 `Solo`。右键输出端口可直接查看对应的颜色或深度。预览在 Pass 完成时采集，Bloom 与 SSAO 横纵模糊的中间结果分别保留。相机深度按近、远裁剪面线性化，法线的 XYZ 映射为 RGB。已裁剪的节点本帧没有输出。列表显示附件原始尺寸，缩略图最长边为 224 像素，放大时最长边为 768 像素。

`Scene Geometry` 支持 PBR、Blinn-Phong、Unlit 及场景图层选择。`Post Effect` 可选引擎内置全屏效果。`Camera Event`、`Custom Buffers` 和 `Screen Text` 可编排脚本绘制与 HUD。`Gaussian Splats` 独立绘制一个 PLY、SPLAT 或 SPZ 资产。实体上的点云由 `Scene Geometry` 的 `Transparent` 层绘制。详见[3DGS 编辑与导出](GAUSSIAN_SPLATTING.md#gs-2-场景和编辑器验收)。`Ray Tracing` 使用 RayTracingAPI 管理的球体场景；`Hybrid Ray Query` 使用当前场景可见的索引三角网格及基础颜色、金属度和粗糙度，可查看 GBuffer、光线查询和降噪结果。接入新的自定义 GPU 算法时，需要为其注册节点并提供可显示的输出附件。

展开顶部 **Renderer settings**，可在独立的滚动区域中调整全局设置。**TAA / CSM Shadows / Forward+** 在各渲染路径下提供实时开关、调试视图和统计：可配置 CSM 级联数（1..4）、最大阴影距离与级联染色，控制 Forward+ 分块剔除、瓦片尺寸（8/16/32/64px）与瓦片密度热力图（实时显示光源数、网格尺寸与每瓦片最大/平均光数），以及开关 TAA、调整历史混合/方差裁剪/锐化与重置历史；Visual graph 还支持 `+ Pass` 添加 `Temporal AA (TAA)` 节点并在 `Directional Shadow` 节点覆写级联数。详见 [TAA、级联阴影与 Forward+ 验收说明](P13_RENDERING.md)。

**Renderer settings → GPU Driven / Indirect Culling** 在各渲染路径及 3D 视口下提供实时开关与统计：可开关 `GPU Driven` 间接合批、`GPU Frustum Cull` 视锥剔除、`Freeze Cull Frustum`（锁定剔除视锥并绘制亮绿色 3D 视锥线框用于直观检视剔除效果）、`Max Dist` 距离裁剪与 `Min Batch` 合批阈值，并实时显示当前执行路径（`gpu_compute_indirect` / `cpu_cull_indirect`）、批次数、提交/可见/剔除实例数与主/阴影间接绘制数。详见 [GPU Driven、间接绘制与 GPU 剔除验收说明](P15_GPU_DRIVEN.md)。

同一栏中的 **Async Compute** 请求把 GPU Driven 剔除交给第二条队列。可在 [巨柱方阵](../assets/scenes/p15_gpu_driven_showcase.scene.json) 的 Game HUD 中直接切换。观察 `Cull queue` 和 `Async dispatches`，固定镜头时柱体和阴影应保持一致。在 `--rhi-report` 中，`hybrid_queues` 表示设备能力，`frame.cull_queue` 记录当帧实际路径及回退原因。详见[异步计算与多队列验收说明](P17_ASYNC_COMPUTE.md)。

顶部折叠栏 **Mesh / Task Shader (Meshlets)** 提供 `Mesh Shader` 总开关、逐 Meshlet 视锥剔除（`Frustum Cull`）、背面法锥剔除（`Cone Cull`）、`Freeze Cull`（锁定剔除相机并显示绿色视锥线框与背面剔除效果）以及 `PBR Shaded / Meshlet Clusters / Normal Cone Heat` 三种视图切换，并实时展示当前路径（`metal_mesh_task` / `vk_mesh_task` / `compute_meshlet_cull` / `cpu_meshlet_cull`）及各阶段 Meshlet 统计。详见 [Mesh / Task Shader 验收说明](P16_MESH_SHADER.md)。

`3D` 的编辑相机每帧独立绘制一次，图中没有 Scene Pass 时也能继续编辑。切换到 `Game` 查看实际运行画面和 HUD。

- 保存 Visual graph 场景时，Editor 会校验退出 Solo 后的图并将其写入 `render.pipeline_graph`。需要保留启用的 Viewport Output。通过 `Graph file` 单独保存的 `.graph.json` 也会退出 Solo。
- 切换到其他渲染路径保存场景时，图保留在 `editor.pipeline_draft` 中，允许草稿暂时没有输出。导出 `.gpkg` 时只打包生效的图和相关资源。
- 打开场景前，Editor 检查图、模型引用和编辑器元数据。模型可通过 `mesh.fallback_model` 指定备用文件。缺少主模型时，Editor 使用备用模型并在日志中提示。场景保存时保留两条路径，包中只收录实际选用的模型。

桌面版 FileSystem 显示最近一次扫描的目录快照。自动扫描在后台检查文件和依赖，主线程应用变化并发送热重载通知。点击 `Scan` 可立即刷新目录。

底部 **Resources** 面板提供实时的 CPU/GPU 内存预算进度条、预算滑条（`CPU MiB`、`GPU Tex MiB`、`GPU Tot MiB`、`Auto-Evict`）、手动 `Trim / Evict Now` 回收、大资源占用排行，以及当前场景的传递依赖闭包与未使用资产体检；在 **Import** 面板选中任意资产时也会展示其传递闭包、缺失/循环依赖告警与反向引用（`Used By`）。CLI 支持 `--resource-report <file.json>` 导出完整 JSON 报告。详见 [资源依赖闭包与内存预算验收说明](P14_RESOURCE_BUDGET.md)。

---

## 三、命令行参数与快捷键速查

### CLI 启动参数
```bash
./build/bin/genesis_editor [options]
  --backend <metal|gl|vulkan|webgpu>   指定图形后端（macOS 默认 Metal）
  --assets <dir>                       指定项目 res:// 资产根目录（默认自动定位 assets/）
  --scene <file.scene.json>            启动时直接打开指定 Schema v2 场景文件
  --editor-socket <absolute-path>      显式开启本机对象级 MCP（macOS / Linux）
  --workspace <3d|2d|pipeline|rhi|profiler|regression|game|studio|agent|center>  指定工作区，rhi 打开 Pipeline 的设备诊断面板
  --regression-dir <dir>               在 Pipeline 的 Regression 面板查看包含 latest.json 的报告目录
  --rhi-report <file.json>             配合 --frames 导出设备能力和最后一帧的实际渲染路径
  --new-game <dir>                     创建新游戏工程并试玩，目录必须不存在
  --game-template <id>                 指定模板，搭配 --new-game
  --game-prompt <text>                 离线解析中英文描述，搭配 --new-game
  --import-package <file.gpkg>         将已有 .gpkg 解包还原回编辑器继续二次编辑
  --export-package <out.gpkg>          将加载的场景直接导出为 .gpkg
  --make-particles-replica <out.gpkg>  一键构建 1:1 复刻版原版 3d particles 场景并导出 .gpkg
  --selftest                           在指定后端执行端到端无头自动化自检套件
```

### 常用快捷键
| 快捷键 | 功能 |
|---|---|
| `Q` / `W` / `E` / `R` | 3D 视口切换：选择 / 平移 / 旋转 / 缩放 Gizmo |
| `X` | 切换 `World` / `Local` 变换坐标系 |
| `F` | 聚焦当前选中节点包围盒 |
| `1` / `3` / `7`（配合 `Shift` 反向） | 切换前 / 右 / 顶正交预设视角，`5` 切换透视/正交投影 |
| 鼠标右键按住 + `WASD/QE` | 3D 视口原地环视与自由漫游飞行（`0.15°/px` 稳态阻尼，正向 Y 轴，`Shift` 加速） |
| 方向键 `↑ / ↓ / ← / →` + `PageUp / PageDown` | 鼠标悬停在 3D 视口时，免按鼠标直接推进/左右平移/升降相机视角（`Shift` 加速） |
| `Alt + 左键` / `中键` / `Shift + 中键` / `滚轮` | 围绕焦点轨道旋转（`0.15°/px`） / 平移 / 指数缩放 |
| `Cmd/Ctrl + Z` / `Cmd/Ctrl + Shift + Z` (`Cmd+Y`) | 撤销（Undo） / 重做（Redo） |
| `Cmd/Ctrl + A` | 打开 `+ Add Node` 节点分类创建弹窗 |
| `Cmd/Ctrl + D` / `Delete` (`Backspace`) / `F2` | 深拷贝选中节点 / 删除选中节点 / 重命名节点 |
| `Cmd/Ctrl + S` / `Cmd/Ctrl + E` | 保存 `.scene.json` / 导出 `.gpkg` 资产包 |
| `Space` | 播放 / 暂停粒子与动态轨迹模拟 |

## 四、通过 MCP 编辑正在打开的场景

### 用临时副本验收

在仓库根目录运行以下命令。脚本通过标准 MCP stdio 启动客户端，连接真实 Editor，原始示例文件保持不变。

```bash
ninja -C build genesis_editor genesis_editor_tests
python3 tools/test_editor_mcp.py --review
```

1. 等待终端打印 `Review copy`。左侧应选中 `Sphere Lit` 和 `Sphere Unlit`，金球升高，青球放大。History 面板应只有一条 MCP 编辑记录。
2. 在 Edit 菜单撤销一次，两球一起还原。重做一次，两球再次改变。Inspector 中青球的 Scale 应为三轴 1.65。
3. 保存后通过 Scene 菜单重新打开终端打印的副本，检查金球 Y 为 2.1，青球缩放保持。关闭 Editor 后脚本清理临时目录。

自动测试用 `python3 tools/test_editor_mcp.py --captures /tmp/genesis-review`，它会启动两个 Editor 进程，分别截取撤销后和从磁盘重开后的画面。默认 Metal，其他后端可传 `--backend gl` 等参数。

### 连接自己的 Editor

默认关闭。仅在信任本机同一系统账户下运行的应用和 Agent 时开启。每个实例使用单独的私有目录。下面的命令在同一个 shell 中启动 Editor 和 MCP 服务。使用 MCP 宿主时，将环境变量的实际值配置给宿主启动的 `genesis_mcp_server.py` 进程。

```bash
dir=$(mktemp -d /tmp/genesis-editor.XXXXXX)
export GENESIS_EDITOR_SOCKET="$dir/live.sock"
build/bin/genesis_editor --workspace 3d --editor-socket "$GENESIS_EDITOR_SOCKET" &
python3 tools/genesis_mcp_server.py
```

连接在整个 Editor 进程内有效，切换场景后要重新读取。仅在 2D / 3D 编辑工作区处理命令，拖动、弹窗和 Studio 任务期间可能返回 `editor_busy`。服务不监听网络端口，MCP 参数不能指定连接地址、另存路径或执行脚本。

| 工具 | 用法 |
|---|---|
| `genesis_editor_snapshot` | 读取当前场景路径、树、选择、版本、保存状态及下一条撤销和重做的名称。UID 使用十进制字符串，父 UID 为 `"0"` 表示根。 |
| `genesis_editor_inspect` | 省略 `uids` 读取当前选择，或显式传入 UID 列表。返回组件清单、每个对象的可读属性和字段规则。 |
| `genesis_editor_select` | 传 `version` 和 `uids` 替换选择。最后一项为主选，空数组清空选择。 |
| `genesis_editor_apply` | 传 `version` 和 `edits` 数组。每项包含 `uid`、`path`、`value`。最多 256 项，整条请求不超过 64 KiB。先校验整批，变更合并成一条历史记录，不自动保存。 |
| `genesis_editor_undo` / `genesis_editor_redo` | 传 `version`，操作与界面共用的历史。执行前检查返回的 `undo` / `redo`，栈顶可能是人工编辑。 |
| `genesis_editor_save` | 传 `version`，保存当前场景的全部修改，包含人工未保存的内容。无路径时先在 Editor 另存。文件修改时间变化时拒绝写入。 |

以 `inspect` 返回的 UID 和版本替换示例值后调用 `genesis_editor_apply`。

```json
{
  "version": "<version>",
  "edits": [
    {"uid": "8", "path": "transform.position", "value": [-3, 2.1, 1.4]},
    {"uid": "11", "path": "transform.scale", "value": [1.65, 1.65, 1.65]}
  ]
}
```

属性以各对象的 `properties` 为准。支持节点名、显隐、局部 TRS、灯光颜色与强度等、相机 FOV 和正交参数，以及普通 2D CanvasItem 的布局、颜色和标签。旋转使用单位四元数 `[x,y,z,w]`，2D 旋转使用度，颜色使用 RGBA。锁定只能由界面解除。媒体、材质、脚本和其他未登记字段不接受远程写入。

版本跟随 Editor 会话、编辑历史和选择变化。它不追踪运行时物理与脚本逐帧写入的值。遇到 `version_conflict` 或通信超时，先重新读取对象并核对意图，避免覆盖人工改动。批量校验错误的 `index` 从 0 开始。

## 五、Pipeline 中的 RHI 能力和降级诊断

在 Pipeline 工作区勾选 **RHI**，或从仓库根目录直接打开双光追示例。

```bash
build/bin/genesis_editor --backend metal --workspace rhi --scene assets/scenes/rhi_diagnostics.scene.json
```

面板上半部分显示上一个已渲染帧的请求管线、实际管线和执行过的光追、Gaussian Splats 源节点。编号与可视化图一致。下半部分显示当前设备和引擎实现提供的能力。**Issues only** 筛选降级与不可用项，**Copy JSON** 复制完整记录。展开 **Device limits and flags** 可以查看设备上报的限制和坐标约定。驱动报告某个标志并不保证每种着色器或纹理格式都能使用。

| 状态 | 判断依据 |
|---|---|
| `full` | 该功能可走首选路径。球体光追的首选路径是 Compute，混合光追的首选路径是硬件内联查询。 |
| `degraded` | 有可用的替代实现。原因列说明计算着色器、片元着色器、CPU 上传或串行队列等路径的限制。 |
| `unavailable` | 设备或 RHI 没有提供该功能，或当帧节点因场景输入、资源、着色器等条件无法产出图像。 |

### 读懂 Diagnosis 列

点击功能名展开详细信息。**Implementation** 显示实际采用的实现，**Prerequisite** 列出首选路径所需的设备能力及探测依据。比如混合光追可以用 `compute_bvh` 正常出图，同时显示驱动没有暴露原生内联查询。设备探测在初始化时进行，不额外创建测试管线或分配测试纹理。

| 诊断 | 含义 |
|---|---|
| Native / Portable | 首选实现可用。原生路径和跨平台实现分别标记。 |
| Engine missing | 缺少引擎实现。即使 Metal 提供对象与网格阶段，Genesis 仍需实现网格绘制管线。稀疏纹理也只是虚拟纹理的一种可选基础。 |
| API limit | 当前 API 或所选标准版本没有对应接口。例如 Metal 内联求交可用，但没有 KHR 风格的 TraceRays 管线。 |
| Driver limit | 当前驱动、转译层或所选队列没有暴露所需特性。查看展开项中的扩展、特性位和队列标志。不能据此判定芯片能力。 |
| MoltenVK limit | Vulkan 确认当前驱动为 MoltenVK，并且缺少所需扩展。展开查看具体扩展名。原生 Metal 的能力需要单独探测。 |
| Not enabled | 物理设备暴露了能力，但当前逻辑设备或提供方未启用。已知依赖缺失或初始化失败会单独归因。 |
| Scene input / Runtime error | 场景输入不足，或初始化、创建资源、绑定及执行阶段出错。先检查当帧节点，再核对设备预判。 |
| Hardware limit / Unknown | 只有直接证据能确认硬件缺失。探测证据不足时保留未知。 |

Metal 通过系统版本、GPU family、光栅化速率图和稀疏页能力做预判。Vulkan 在独立的查询链上读取可用扩展和物理设备特性，不将探测项加入逻辑设备创建链。OpenGL 检查上下文版本和相关扩展。WebGPU 报告 Genesis 使用的核心 API 范围，不推断底层 Metal 或 Vulkan 设备的全部能力。

#### Vulkan 运行环境

**Driver** 显示所选物理设备返回的驱动名称与版本信息。macOS 上的 **Loaded image** 显示当前进程加载的 MoltenVK 动态库路径，无法唯一确定时显示 `unknown`。路径取自运行中的进程，安装新的 SDK 或 Homebrew 软件包后可在这里核实切换是否生效。诊断信息在设备初始化时采集。

| Vulkan API 字段 | 读法 |
|---|---|
| Loader | Vulkan Loader 支持的实例 API 版本 |
| Requested | 引擎创建实例时请求的版本，目前最高为 1.2 |
| Device (instance) | 当前实例中物理设备报告的版本。MoltenVK 可能根据请求版本限制返回值，不能据此推断驱动能支持的最高版本 |
| Effective | 本次引擎协商采用的版本，取请求与设备报告中的较低值。可选扩展仍需逐一探测 |

**Copy JSON**、`--rhi-report` 和 `--profile-report` 的 `vulkan_runtime` 包含同一份运行环境快照。无法确认的路径在 JSON 中留空。为兼容已有工具，MoltenVK 缺失扩展时仍保留 `cause=driver_limited`，另外标记 `translation_limited=true`。仅特性位为假、队列能力不足或驱动身份未知时，不推断转译层限制。引擎尚未接入的路径还需查看原因列。

**Logical device** 行分别显示 Ray Query、TraceRays 和 Indirect 是否在逻辑设备上启用。**RT prerequisites** 显示共享依赖的探测结果。复制 JSON 后，依次查看 `features[].probe` 的物理设备证据、`vulkan_rt.dependencies` 和 `vulkan_rt.enabled`、`primary_rt` 的可用能力，最后核对 `frame.routes` 的实际路径。`vulkan_rt.init_failed` 按能力记录设备协商或原生模块初始化失败。即使 TraceRays 关闭，具备原生内联查询的设备仍应显示 `inline_query`。仅有 TraceRays 时混合节点仍走 `compute_bvh`。切换到 **Profiler** 可核对同一场景的逐帧路径。

在示例里隐藏 Sphere，混合光追节点应显示缺少可见索引网格，设备能力保持不变。恢复可见性后错误应消失。取消勾选 **RHI**，打开 **Pass inspector**，选中光追节点输出即可对照路径与附件画面。RHI 面板独立记录路径，关闭附件预览，不发起诊断用像素回读。图编译失败回退到 Forward 时，面板显示失败原因。编辑视口跳过主管线会显示 `editor_only`。

### 生成可复核的桌面矩阵

```bash
python3 tools/test_rhi_matrix.py --out /tmp/genesis-rhi-review
build/bin/genesis_tests --all-backends --filter pipeline_inspector
build/bin/genesis_tests --all-backends --filter hybrid_rhi
```

脚本为每个后端启动独立 Editor，输出 `matrix.md`、各后端的 JSON、日志和截图。可以用 `--backends gl vulkan` 指定子集。初始化失败会使测试返回非零。报告只适用于当前机器、驱动和构建。桌面 WebGPU 通过 wgpu-native 运行，浏览器需要另外验证。

单独导出可使用 `--headless --workspace rhi --frames 12 --rhi-report /tmp/device.json`。JSON 的 `features` 是设备预判，`frame.routes` 是实际执行的源节点，`frame.fallback` 是整条渲染管线回退的原因。空的节点列表表示当帧没有记录到受监测的节点。报告不包含逐 Pass GPU 耗时。

报告版本 `schema_version = 2` 保留原有 `status`、`path` 和 `reason`。设备与当帧条目新增 `implementation`、`cause`、`probe.state` 和 `probe.evidence`。自动化优先使用这些结构化字段。举例来说，`probe.state = exposed` 与 `cause = engine_missing` 可以同时成立。替代路径可进一步区分 `portable`（可移植）、`emulated`（模拟）和 `fallback`（回退）。

## Pipeline Profiler

[升级路线及验收顺序](ENGINE_UPGRADE_ROADMAP.md) 中的 P0-3。桌面 Editor 默认跨工作区记录帧数据，无需打开 Tracy。进入 **Pipeline → Profiler** 可直接回看 3D 视口。打开 Profiler 会关闭 Pass 附件预览，保留之前的采集数据。

1. 清空冷启动记录，保持 **Record** 勾选，设置 **Slow ms**（默认 33.3 毫秒）。返回 3D 拖动、绕转或编辑材质。想快速验证捕获，可暂时调低阈值。
2. 回到 Pipeline，用 **3D spike** 调出最近一次 3D 慢帧，或在 **Slow captures** 选历史帧。**Worst** 固定最慢的超阈值帧，**Live** 恢复跟随当前工作区的最近完成帧。点击柱形图也可固定任意帧。固定查看时后台仍会采集，关闭 **Record** 可停止新采集。
3. 核对帧号、工作区、路径、最大 CPU 阶段和等待位置。按 Node 编号匹配源节点的状态、执行路径和 Pass 行。**Copy JSON** 复制所选帧。**Clear** 清空记录并保留阈值。历史保留 300 帧、最近 32 个超阈值帧，另保留固定帧、最慢帧及最近一个 3D 慢帧。每帧最多 128 行，超出部分计入 `dropped_passes`。
4. 需要比较预览成本时，退出 Profiler 并打开缩略图或 Pass inspector，再回到 Profiler 选择之前的 Pipeline 帧。预览拷贝行包含目标像素数和录制开销。时间线以当前阈值的 1.6 倍封顶，悬停显示原始毫秒数，橙色按采样时的阈值标记。

### Tracy 联合采集

勾选 **Record** 控制 Editor 历史记录。Tracy 连接状态独立显示为 `not built`、`waiting` 或 `connected`。使用 `--no-profile` 启动时默认不写入 Editor 历史。连接 Tracy 后，两端共享 CPU 埋点、帧号、Pass 序号和 GPU 时间戳。Tracy 的 Messages 视图中按 `frame` 和 `pass` 查找，分别对应 JSON 的 `frame` 和 `pass_id`。其中 `tracy_connected` 表示开始记录该帧时的连接状态。详见[联合采集与验证](PROFILING.md#shared-frame-capture)。

### 指标与范围

- `wall_ms` 从 Editor 调用 tick 到当帧编辑器任务完成，包含等待。按此值触发慢帧。模拟步长单列。最小化和未成功取得帧的循环不进入历史。
- CPU 阶段记录主线程的实际耗时。上传字节数取 RHI 写入调用的请求大小。资源导入记录次数、耗时和最后一个路径。等待位置记录同步 API 整个调用的耗时，包含可能的驱动工作。帧表按位置累计，Pass 表列出最长单次调用。嵌套细节和 GPU 区间可能重叠，不可累加成帧时间。
- Metal 记录帧命令缓冲区及可用的顶点开始到片元结束区间。Vulkan 使用图形队列时间戳并在已有帧栅栏完成后读取。OpenGL 优先使用时间戳，只支持 elapsed query 时仅显示整帧。桌面 wgpu-native 使用首个光栅阶段开始至最后光栅阶段结束的跨度，独立计算和呈现可能不在范围内。异步查询按提交帧关联，当前驱动缺失或未完成的样本显示为横线或空值。不同后端的 GPU 整帧范围有差异。
- 采集不保留历史图像，不为计时发起图像回读。GPU 查询数据使用有限缓冲，槽位忙时允许跳过采样。命令行导出结束时会等待在途结果。基准测试默认关闭采集，使用 `--benchmark-profile` 做对照。基准测试自身逐帧同步，数据口径与实时视口不同。

### 自动验收

```bash
python3 tools/test_frame_profiler.py --out /tmp/genesis-profile-review
build/bin/genesis_editor --backend metal --workspace 3d --headless --frames 120 --profile-report /tmp/viewport.json
build/bin/genesis_editor --backend metal --workspace profiler --scene assets/scenes/rhi_diagnostics.scene.json
```

`--profile-report` 需要 `--frames`，可搭配 `--slow-ms 16.7`。JSON 包含设备能力、近期帧、慢帧列表和最慢帧。浏览器 WebGPU 不在桌面专项测试范围内。
