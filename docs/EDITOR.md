# Genesis Standalone Editor (`editor/`) 架构与使用手册

`Genesis Editor`（可执行文件 `build/bin/genesis_editor`）是基于最新 `develop` 分支公共 API 构建的 **Godot 4 风格独立 3D / 2D / VFX 场景与资产包编辑器**。

---

## 一、核心架构原则

### 1. 严格物理隔离与单向依赖
- 全部编辑器代码独立存放在仓库根目录 [`editor/`](../editor/) 下，划分为三层：
  - **`editor/core/`**：`EditorMetaComponent`（稳定 64-bit UID、节点分类、递归显隐/锁定、2D 画布变换、参数化轨迹）、有序多选集 `SelectionManager`、混合事务型 `UndoRedoManager`、全量 **18 类 ECS 组件动态注册表 `ComponentRegistry`** 与预设场景构建器 `SceneTemplates`。
  - **`editor/bridge/`**：100% 单源桥接层——`AssetPipelineBridge`（直连 `engine.assets()`）、`SceneIoBridge`（直连 `Genesis::Scene::saveToText / loadFromText` Schema v2 + 顶层 `"editor"` 元数据块）、`PackageExporter`（2D+3D 混合场景一键导出标准 `GENPKG01` `.gpkg` 与反向重导入编辑）。
  - **`editor/ui/`**：Godot 4 Modern 深色圆角主题与自绘抗锯齿矢量图标库、`SceneTreeDock`、`InspectorDock`、`FileSystemImportDock`、离屏 `HDR -> ACES Tonemap -> LDR` `Viewport3D` + 94px 恒定屏幕尺寸 `Gizmo3D`、带像素标尺的 `Viewport2D`、`PipelineGraph` 可视化工作区与底部 5 合 1 工具栏（`VFX Timeline` / `Output` / `History` / `Debugger` / `AI Copilot`）。
- **零引擎污染**：`src/genesis/` 不包含任何编辑器面板或私有格式逻辑，`GenesisEditor` 单向链接 `GenesisEngine`。

### 2. 100% 单源复用 `develop` 基础设施（零重复造轮子）
| 子系统 | 编辑器复用接口 | 能力表现 |
|---|---|---|
| 资产管线与 VFS | `engine.assets()` (`Assets::AssetPipeline`) | `res://` 虚拟路径浏览、`compatibleImportTypesForPath` + `importParamSchema` 动态驱动 `Import` 面板、`<file>.import` 侧车读写、纳秒级 `mtime` 实时热重载、OS 外部文件拖入（`engine.input().droppedFiles()`）自动导入 |
| 场景序列化 | `Genesis::Scene::saveToText / loadFromText` | 废除私有场景 JSON 方言，直接使用引擎原生 Schema v2 `.scene.json`；编辑器专属元数据（UID、锁、2D 画布信息、参数化轨迹）保存在顶层 `"editor"` 扩展字段，运行时自动忽略，重回编辑器 100% 无损恢复 |
| 渲染管线图 | `engine.render().pipelineGraph()` | 中央 `Pipeline` 工作区直接可视化编辑 Pass 拓扑、端口连线、开关与预设切换，实时作用于离屏 3D 视口 |
| AI 场景生成 | `Genesis::AI::AiSceneGenerator` | 底部 `AI Copilot` 面板后台异步生成或增量微调当前场景，自动接入 TTADK `llmbox/gpt-6.1-sol` 并在离线环境自动回退内置确定性语义合成器 |

---

## 二、核心功能矩阵

1. **左侧 `Scene` 层级树**：
   - 支持分类创建 **17 种 3D / 2D / 环境 / 音频节点**；
   - 支持拖拽改父级（内置 `wouldCreateHierarchyCycle` 祖先环路拦截，并自动换算保持世界坐标 `Transform` 不跳变）；
   - 每行最右侧对齐 **`[眼睛 visible]`（树级递归显隐传播）** 与 **`[锁 locked]`（防误选/防拖拽锁定）** 开关；
   - 支持搜索过滤、`F2` 内联重命名、`Cmd/Ctrl+D` 深拷贝（自动克隆独立材质实例）。
2. **右侧全动态 `Inspector` 属性检查器**：
   - 覆盖引擎全部 **18 种 ECS 组件**（`Transform`, `Mesh`, `Light`, `Camera`, `CameraController`, `Environment`, `ParticleEmitter`, `RigidBody`, `Collider`, `HingeJoint`, `GaussianSplat`, `Text`, `SpriteAnimation`, `AnimationPlayer`, `Script`, `Tag`, `AudioListener`, `AudioStreamPlayer` 等）；
   - 底部 **`+ Add Component...`** 分类搜索弹窗动态挂载任意缺失组件；
   - **每个非 `Transform` 组件折叠栏最右侧均提供红色 `[X]` 直接移除按钮**，移除与新增均通过单组件 JSON 快照推入 `UndoRedoManager`，`Cmd+Z` / `Cmd+Y` 100% 无损恢复；
   - **独立材质与 5 槽贴图编辑**：新建或复制几何体自动创建专属材质实例（杜绝共享默认材质连带污染），支持 `Lit / Subsurface / Cloth / Unlit` 着色模型及 **BaseColor / MetallicRoughness / Normal / Occlusion / Emissive** 5 大纹理槽位的下拉选择、从 `FileSystem` 拖拽赋图与 `[X]` 清空；
   - **6 种程序化基础几何体**：完整支持 `Box / Sphere / Cylinder / Capsule / Plane / Torus` 创建、实时切换、序列化与 `.gpkg` 导出。
3. **中央四工作区（`3D | 2D | Pipeline | Game`）**：
   - **`3D`**：独立 `EditorCamera3D`（绝不覆盖场景内 `Camera3D` 实体位姿），离屏 `RGBA16F HDR -> ACES Tonemap -> RGBA8 LDR` 双缓冲渲染，94px 屏幕恒定像素尺寸平移/旋转/缩放 Gizmo（含双轴平面柄、Ctrl 步进吸附、Esc 取消回滚），相机视锥/点光球/聚光锥/粒子发射器形状辅助线框，右上角可点击 XYZ 方向标；
   - **`2D`**：带顶部/左侧像素标尺与 `1280×720` 设计安全框的独立 2D 画布，支持 `Node2D / Sprite2D / Label2D / ColorRect2D` 框选与 2D 平移/旋转/缩放手柄；
   - **`Pipeline`**：可视化编辑 `PipelineGraph` 渲染节点拓扑与预设；
   - **`Game`**：实时切换至场景主 `Camera3D` 预览最终运行时画面与 2D HUD 叠加效果。
4. **底部 `VFX Timeline` 与一键 `.gpkg` 打包**：
   - 支持 **0 ~ 30s 确定性时间轴 Scrubbing**（固定时间步长 `1/60s` 重建任意时刻 `t` 的全部粒子发射器与参数化轨迹状态）；
   - 点击右上角 **`Export .gpkg`** 即可将 3D + 2D 混合场景（自动将 2D 画布元素烘焙为运行时 `screen_space` 组件、将参数化运动烘焙为 `scripts/editor_motion.lua`、收集全部纹理/HDR/模型/音频并计算 CRC32 + zlib 压缩）导出为标准 `GENPKG01` 单文件包。

---

## 三、命令行参数与快捷键速查

### CLI 启动参数
```bash
./build/bin/genesis_editor [options]
  --backend <metal|gl|vulkan|webgpu>   指定图形后端（macOS 默认 Metal）
  --assets <dir>                       指定项目 res:// 资产根目录（默认自动定位 assets/）
  --scene <file.scene.json>            启动时直接打开指定 Schema v2 场景文件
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
