# Genesis Render

> **最新更新 — [移动端短视频、音频与纹理适配（P3-5，待人工验收）](docs/P35_MOBILE_MEDIA.md)**
>
> `Game Center → Export mobile...` 自动在副本中转换短视频、静态 WebP、AAC/M4A、Ogg/Opus 和 FLAC，按需无损重压 PNG。视频使用导出机上的 FFmpeg，手机端通过原生组件异步播放。独立视频帧可能增大包体，`--check-only` 可查看转换前后的实际大小。原工程和桌面包不变。
>
> **[Android AAB / iOS IPA 本地签名导出（P3-4）](docs/P34_RELEASE.md)**
>
> 在 `Game Center → Export mobile...` 选择 `Android AAB (signed)` 或 `iOS IPA (signed)`，指定应用 ID、版本、构建号与外部签名配置，确认后才构建并签名。导出不会安装或上传。原 APK、模拟器和未签名真机 `.app` 入口保留。
>
> Android 已用临时测试密钥验签并还原通用 APK。iOS 已验证真机编译、图标、临时本地签名和归档解包；正式分发仍需匹配的 Apple Distribution 身份和描述文件实测。
>
> **[WebAssembly / WebGPU 网页游戏发布（P3-3，已验收）](docs/P33_WEB.md)**
>
> 用 `bash scripts/build_web_player.sh` 构建一次通用 Web Player。重启新版 Editor，在 `Game Center → Export Web... → Export Web` 导出已保存的工程或 `.gpkg`，点 `Preview in browser` 本机试玩，结束时点 `Stop preview`。只生成本地静态站，不会自动上传。
>
> Web 版运行同一套引擎和 Lua 游戏脚本。游戏内容变化只需重新导出。需要支持 WebGPU 的浏览器和 localhost 或 HTTPS；不支持实时摄像头、V8 和视频解码。
>
> **[七种游戏模板与可复用玩法模块（P5-5，已验收）](docs/GAME_STUDIO.md#模板与参数)**
>
> 重编后进入 `AI Game Studio → Local templates`，选择 **Signal Rush**（限时反应）或 **Echo Circuit**（序列记忆），点 `Create & Play`。按空格开局，用数字键 1–4 或点击方块。`Template modules` 列出模板使用的 Lua 模块。本地创建不需要模型或 Python。
>
> Editor、CLI、MCP 和 Game Agent 共用模板清单。`python3 tools/genesis_cli.py templates --json` 可查看操作、默认回放和依赖；`init` 的 `--module round` 可为其他 Lua 模板加装回合、生命和连击计分模块。
>
> **[Game Agent 多轮增量编辑（P5-4，已验收）](docs/GAME_STUDIO.md#多轮增量编辑)**
>
> 重启新版 Editor，在 `Game Center → Continue editing → Game Agent` 修改已有游戏。默认开启 `Keep previous checks`：除了新需求，还会在新工程和同一个独立包上分别回放最多前三轮操作，检查原有规则和素材。要替换旧规则时可取消勾选，在设计里确认 `RESET`。
>
> `Restore previous` / `Redo update` 可跨重启撤销和重做最近 8 步已应用的 Studio 更新。回退后应用新草稿会清空重做记录。离线 `Verify & Cover` 也会复验已保留的操作。
>
> **[游戏摄像头与人脸、手势交互（P5-3，Mac 真人吹蜡烛已验收）](docs/GAME_STUDIO.md#摄像头与视觉交互)**
>
> 重编并重启 Editor / Player。`Inspector → Add Component → Vision & Interaction` 添加 `CameraCapture`、`FaceTracker`、`HandTracker`，在 `Game` 视口点 `Enable camera` 授权本次预览。退出预览释放设备。独立 Player 也会先询问。场景与包只保存配置，识别模型由宿主的 `assets/vision` 提供。
>
> Game Agent 从 Player 读取接口并检查接线。自动试玩可以回放归一化嘴部位置与撅嘴系数，不打开摄像头；镜像、真人识别与操作手感必须单独验收。详见 [Vision 组件说明](docs/VISION.md#游戏运行时)。
>
> **[Game Agent 双帧装配复核与修复（P5-2.1，待人工验收）](docs/GAME_STUDIO.md#双帧装配复核与修复)**
>
> 重编并重启 Editor / Player。在 `Game Agent` 勾选 `Visual review → Compare frames & assets`，再执行 `Review design → Generate & Test`。当前模型会收到两帧试玩画面、本轮新生成的图片缩略图和装配信息，可能额外计费。两项均默认关闭，摄像头场景与离线验证跳过复核。
>
> 在 `Frames & assets` 核对实际画面与素材。两帧重复出现的同一问题可触发一次修订；采用后可用 `Before repair` 对照。没有改善或改变已验证的玩法快照时保留首版。
>
> **[Game Agent 素材装配验收（P5-2，待人工验收）](docs/GAME_STUDIO.md#素材装配验收)**
>
> 重新构建 Editor 和 Player。通过 `AI Game Studio → Game Agent → Review design → Generate & Test` 生成素材，在试玩结果的 `Asset assembly` 查看本轮每项素材的来源、工程与独立包内容比对、画面或引用检查。应用后可用 `Verify & Cover` 离线复验。
>
> 2D 检查角色和目标的截图像素与图集取帧；3D 检查运行中模型是否进入主相机视野，指定枢轴时只认对应实例。遮挡、朝向和音效触发时机仍需人工确认。外部素材仍需单独授权。
>
> **[Game Agent 结构化设计审阅（P5-1，已验收）](docs/GAME_STUDIO.md#结构化设计审阅)**
>
> 重新构建并启动 Editor，在 `AI Game Studio → Game Agent → Review design` 对照原文检查操作、画面、模型假设和逐条验收条件。需要调整时点 `Revise prompt`，确认后点 `Generate & Test`。外部素材费用仍需单独批准。
>
> 工程和独立 `.gpkg` 都会回放同一组输入并检查约定的游戏状态。画风、手感、持续时间等标为 `manual`，需要人工试玩。应用后可用 `Verify & Cover` 离线复验。
>
> **[移动端持续性能和热管理（P3-2，已验收）](docs/P32_MOBILE_PERFORMANCE.md)**
>
> Redmi Note 9 Pro 上，Ion P32 前台运行 15 分钟，平均提交 59.63 FPS，2 个间隔超过 33.33 ms，PSS 未持续增长。测试为 USB 供电，不能推算续航。冷启动与后台恢复后的输出尺寸不同，详见实测记录。
>
> `adaptive` 会结合系统热状态限制继承默认设置的 3D 场景分辨率，保留 HUD 和触摸坐标。移动端低内存时额外回收闲置音频和冷纹理。纹理预算检查改为直接读取缓存总量。
>
> 导出时开启 `--profile`，手动启动诊断包后运行 `python3 tools/genesis_cli.py profile-mobile --app-id org.genesis.ioncheck --seconds 900 -o ion-run.json`。命令只采集已运行的 Android 游戏，不安装或启动应用。iOS 控制台日志可用 `profile-mobile --log ios.log` 离线分析。
>
> **[Android / iOS 原生 Player 与移动端导出](docs/P31_MOBILE.md)**
>
> 重编后打开 `Game Center → Export mobile...`，选 Android、iOS 模拟器或 iOS 真机。`Build only` 只生成产物；Android 和模拟器可另选 `Build and install...` 并确认安装。默认按游戏生成独立应用 ID，支持自定义名称和图标。覆盖旧包须沿用原 ID 和签名。
>
> `python3 tools/genesis_cli.py export-mobile games/ion_overpass --platform android --check-only` 可先离线检查工程或 `.gpkg`；将 `--check-only` 换成 `-o build/mobile/ion-check` 即可构建。旧精灵尺寸仅在可验证宽高比匹配时在导出副本中转换。`2d_top_down` 模板在手机上显示摇杆，桌面保留键盘。其他游戏可用 `input.touch_enabled`、`renderer.safe_area`、`game_ui:joystick` 和 `game_ui:buttonDown` [接入多指操作与长按](docs/P31_MOBILE.md#触摸和安全区)；导出不会自动改写旧脚本。
>
> 移动端默认按 GPU 耗时调整 3D 分辨率，HUD 保持输出分辨率；可用 `--quality scene|adaptive|quality|performance` 选择策略，`--profile` 查看真机采样。已指定分辨率的场景优先；在 Editor 的 `Scene resolution / VRS` 勾选 `Use Player resolution defaults` 后重新导出可恢复继承。桌面默认画质不变。
>
> **[Ion Overpass：原生 3D 高架竞速示例](docs/ION_OVERPASS.md)**
>
> 重新构建并启动 Editor，打开 `Game Center → Ion Overpass → Preview`，或运行 `./build/bin/genesis_player --project games/ion_overpass --backend metal`。空格起跑，A/D 转向，按住 W 增压，近距离超车回能。车辆、桥段、材质、灯光与碰撞体均可在工程中查看。Editor 现在保留导入模型的原始多材质，导出游戏入口场景时也保留按键与存档配置。
>
> **[游戏试玩暂停](docs/GAME_STUDIO.md#game-center)、[关键素材双帧验收](docs/GAME_STUDIO.md#屏幕精灵与离线画面检查)与 [3D 装配约束](docs/GAME_STUDIO.md#3d-资产装配与镜头检查)**
>
> 离开 `Game` 会同时冻结游戏时钟、脚本、物理、动画、粒子和混音，返回后从原位置继续。新建或重做 2D 游戏时，Studio 在两帧实际画面中逐一检查角色和目标，覆盖 ECS 和 GameUI；工程与独立 `.gpkg` 画面差异过大会中止验收。新计划生成多个 GLB 时，每个模型都须声明独占部件，报价前检查。
>
> **[2D 游戏：屏幕精灵、特效和界面同帧验收](docs/GAME_STUDIO.md#屏幕精灵与离线画面检查)**
>
> 修复屏幕背景遮挡特效和 HUD、部分 PNG 颜色偏暗，以及脚本把向量写入宽度后精灵消失的问题。`Game Agent` 使用带属性类型的引擎接口，并在工程与独立 `.gpkg` 中检查精灵提交、入镜和可比对的图像像素。重编并重启 Editor 与 Player 后，用 `Verify & Cover` 离线检查旧游戏；旧场景和脚本若报 `size` 错误，需按指引修正，不会自动改写。
>
> **[Game Agent：自动整理外部精灵图集](docs/GAME_STUDIO.md#外部精灵图集与本地重试)**
>
> Studio 可把边界清晰的横排、竖排或规则网格整理为 2–8 帧透明横图，保留主体附近可明确归属的独立亮片、火星等细节。对均匀底色上的低对比烟雾、柔光等图集，整组估算透明度以保留淡入淡出。若本地校验失败，草稿会保留已解码的原图和可用回执。保持 Editor 打开，点 `Check original task` 优先本地重试；`Already verified, no new charge` 表示无需重复生成，`New submission` 表示批准后会重新付费提交。
>
> **[Game Agent：找回已生成的 AI Studio 图片](docs/GAME_STUDIO.md#素材超时与原任务查询)**
>
> 修复了图片已生成、却按模型资源查询而取图失败的问题。已有草稿请保留 Editor 窗口，点 `Check original task`。看到 `Already verified, no new charge` 后，只需核对剩余任务的报价，无需重新生成该图。
>
> **[Game Agent：3D 资产装配与镜头检查](docs/GAME_STUDIO.md#3d-资产装配与镜头检查)**
>
> 新建 3D 游戏时，Studio 检查重复部件，读取 GLB 几何范围，校验静态模型的入镜、朝向和交互锚点。`ground_align` 现在按旋转缩放后的包围盒对齐。旧工程可用 `Verify & Cover` 离线查看初始布局建议；不会自动修改模型或场景。
>
> **[脚本接口修复与鼠标拖动回放](docs/GAME_STUDIO.md#脚本接口与本地修复)**
>
> Studio 向模型提供真实方法名、签名和只读属性。若草稿因 `input:mouseButtonDown` 校验失败而中断，保留当前窗口，点 `Resume draft`。匹配已知错误时先在本地修复鼠标与音频绑定，复用现有素材，在工程与独立包中试玩。确认结果后再 `Apply & Play`。
>
> **[素材超时与本地背景](docs/GAME_STUDIO.md#素材超时与原任务查询)**：有未完成的草稿时不要重启 Editor。支持的 AI Studio 适配器会显示任务 ID、耗时和服务返回的进度。超时后用 `Check original task` 查回原结果；独立背景失败也可选 `Use local background`。已打开的旧窗口仍用 `Review retry cost`，旧断点缺少任务 ID 时，先核对清单中的 `LOCAL background (0 credits)` 和剩余外部任务。
>
> **[模型与费用确认](docs/GAME_STUDIO.md#外部素材与费用确认)**：在 `AI Game Studio → Game Agent → Check providers` 查看语言模型、素材能力、单价和余额。默认不生成外部素材。`External artwork`、`External 3D` 和 `Auto-rig` 复用本机 Asset Hub CLI。`Review design` 起就可能产生文本费用；核对素材、上传内容和费用上限后，点 `Approve & continue` 才会提交清单中的付费任务。超时不等于未扣费。
>
> **已有游戏**：重新构建并重启 Editor，打开 `Game Center → Preview`。游戏文字按需加载字形并尝试本机中文字体；按钮会针对缺省或误传的文字色自动调整对比度。旧版误绘的部分横向图集会显示首帧，动画用 `game_ui:spriteFrame`。旧封面需重新执行 `Verify & Cover`，详见[游戏文字与图集](docs/GAME_STUDIO.md#游戏文字与图集)。
>
> **生成质量**：复杂游戏可分场景、玩法、HUD 三步实现。技术试玩、缺字与图集检查、画面和需求匹配度分开显示。`Visual review` 每份草稿单独选择，默认关闭，可能额外计费。[查看发送内容与验收范围](docs/GAME_STUDIO.md#素材与视觉复核)。
>
> **生成或修改玩法**：`AI Game Studio → Game Agent`，输入“给霓虹躲避加一个按 E 触发、冷却 3 秒的护盾，显示剩余时间”，点 `Review design`，确认设计后点 `Generate & Test`。编辑器复用仓库 Skill、CLI、MCP 与 Player，在临时工程中修改 Lua 和场景，校验并回放独立 `.gpkg`。看过试玩截图和差异后点 `Apply & Play`。需配置模型及 Python，见[环境与数据说明](docs/GAME_STUDIO.md#game-agent)。
>
> **查看进度与续作**：生成时显示模型名、首段文本耗时、已生成字符数和最近一次输出时间。收到流式完成事件后立即进入下一步；若中断，点 `Resume draft` 重试当前阶段。仅当前编辑器会话保留临时草稿，详见[模型请求与续作](docs/GAME_STUDIO.md#模型请求与续作)。
>
> **浏览旧作**：顶部独立 `Game Center` 默认发现 `~/GenesisGames`、仓库 `games/` 下的示例和内置包；其他位置用 `Folders → Scan`。可搜索、预览或继续编辑。已有标准 Lua 工程在 `Game Agent → Verify & Cover` 可离线补封面和游戏包。
>
> **[试玩音频](docs/GAME_STUDIO.md#game-center)**：全局、2D、3D 的非循环音效每次触发只播放一次。切出 `Game` 时暂停游戏脚本和音频，切回后背景音乐从原进度继续；游戏内已暂停的声音不会被强制恢复。已有工程重启新版 Editor 即可生效。
>
> **不用模型**：在 `AI Game Studio → Local templates` 选择躲避、收集、平台跳跃、卡牌、3D 街机、反应或记忆模板，点 `Create & Play`。`Apply prompt` 只预览参数，`Update & Play` 应用，`Cmd+E` 导出 `.gpkg`。
>
> **[视频与序列帧](docs/VIDEO_SPRITE.md) · [macOS 验收步骤](docs/MEDIA_MAC_ACCEPTANCE.md) · [性能分析与优化方案](docs/MEDIA_PERFORMANCE.md)**
>
> 在 Editor 的 `+ Add Component... → 2D & UI` 添加 `Video Player` 或 `Sprite / Sequence Animation`，从 `FileSystem` 拖入素材，编辑初始帧、速度、循环和分层，在 `Game` 核对后导出 `.gpkg`。视频异步解码，可实时开关 `Audio`、调节音量和混音总线；序列帧支持规则图集、散图和变帧时长。运行 `./build/bin/genesis_demo --scene video_sprite` 体验示例。桌面四后端可用 FFmpeg；原生 Player 无 FFmpeg 时可播放已转换的移动短视频，浏览器仅显示可用海报。
>
> 优化了编辑器重复渲染、视口缩放和资源列表刷新；修复视频换源时旧纹理失效、树显隐、媒体导出布局不一致和跨场景材质混入。性能报告提供同一二进制的 A/B 命令和测量范围。
>
> **Godot 4 风格独立 3D / 2D / VFX 场景与资产包编辑器（`editor/` → `build/bin/genesis_editor`）**：架构与使用手册见 [`docs/EDITOR.md`](docs/EDITOR.md)，1:1 复刻原版粒子场景教程见 [`docs/PARTICLE_SCENE_REPLICATION.md`](docs/PARTICLE_SCENE_REPLICATION.md)，macOS 四后端编译与验收指南见 [`docs/EDITOR_MAC_ACCEPTANCE.md`](docs/EDITOR_MAC_ACCEPTANCE.md)。
> v8（架构性能优化 + AI Native 场景工作台 + 可视化 Graph 流水线编辑器）方案见 [`docs/ENGINE_OPTIMIZATION_PLAN.md`](docs/ENGINE_OPTIMIZATION_PLAN.md) 与 [`docs/OPTIMIZATION_AND_V8_REPORT.md`](docs/OPTIMIZATION_AND_V8_REPORT.md)；v2（v7 融合版）交付入口见 [`DELIVERY.md`](DELIVERY.md)，基础四后端报告见 [`docs/TEST_REPORT.md`](docs/TEST_REPORT.md)。

跨平台（macOS / Linux / Windows）实时渲染引擎：**OpenGL / Vulkan / Metal / WebGPU（wgpu-native & Dawn/Emscripten）四大后端**，提供跨后端逐像素比对与组件回归测试；
ECS、glTF/GLB/FBX/OBJ 导入、PBR + IBL、动态阴影 / SSAO / Bloom、FrameGraph 动态管线、
Tracy v0.14.1 性能分析、HDR 色调映射与后处理、ImGui UI，
以及各阶段核心能力：

- **完整 RTTI 脚本系统**：Lua 通过通用反射绑定访问 **25 个**引擎类型（实体、全部组件、材质、渲染纹理、网格、CommandBuffer、渲染器、设置、输入、物理系统、动画组件），**可以完全用脚本搭建真实场景与渲染管线**；
- **引擎级 CommandBuffer**：录制（组织逻辑）与执行（渲染）分离；任意网格 × 任意材质 × 任意矩阵、渲染到纹理、带 12 种效果的 blit、2D/3D 图元与文字；可注入内置管线的 6 个时机，或以 **Custom 管线模式**由用户命令缓冲构建整帧；
- **材质系统**：可编辑材质对象（PBR 参数、Cook-Torrance/Blinn-Phong/Unlit、混合/剔除/深度状态、5 个纹理槽可接文件或渲染纹理、UV 变换、克隆），**UI 实时编辑 + 实时预览**；
- **SDF 文字**：2D 屏幕文字、3D 世界文字（公告牌/任意朝向）、实体文字标签、描边。
- **v4 新增能力**
  - **运行时特效资源包（`.gpkg`）**：单文件携带 scene / 材质 / 三端 shader（GLSL、SPIR-V、MSL）/
    贴图 / Lua + JS 脚本 / 配置；离线制作工具 `tools/genesis_pack.py`，运行时动态挂载与解包；
  - **JavaScript（V8）脚本**：与 Lua 完全对齐的通用 RTTI 绑定，可建场景、改建材质、录制
    CommandBuffer、调用物理与输入；每个脚本独立 V8 Context + `start/tick` 生命周期；
  - **物理系统**：刚体、球/盒/平面/胶囊碰撞体、碰撞检测与响应、摩擦/弹性/休眠、铰链关节
    （限位/电机）、触发器、射线检测，以及独立 Physics lab 页面；
  - **完整小游戏 Cascade**：资产全部打包进 `.gpkg` 运行时加载，包含刚体/碰撞/铰链、JS 玩法脚本、
    HUD、计分/计时/胜负/重开；
  - [**3D Gaussian Splatting**](docs/GAUSSIAN_SPLATTING.md) 支持 PLY、SPLAT、SPZ、0–3 阶球谐、各向异性投影、跨点云深度排序与实例绘制，提供 GPU 计算和 CPU 回退。可在 Editor [拖放点云、编辑场景并导出 GPKG](docs/GAUSSIAN_SPLATTING.md#gs-2-场景和编辑器验收)。
- **v5 新增能力**
  - **动画系统**：屏幕与世界空间序列帧（规则图集、`.sprite.json` 或 `.seq.json`）、异步视频（可选音轨）与 3D 顶点动画
    （compute shader 写入顶点流，支持 OpenGL 4.3+ / Vulkan / Metal 三端）；
  - **四大公共 API**：`RenderingAPI` / `ComputeAPI` / `RayTracingAPI` /
    `EncoderDecoderAPI`，旧 API 保持兼容，全部原有测试与像素比对继续通过；
  - **GPU Ray Tracing**：基于 Compute API 的跨后端光线追踪（球/平面求交、阴影、反射），
    独立 Ray tracing lab；原生 RT 扩展可在同一 API 后替换；
  - **Encoder & Decoder**：直接链接 libavcodec/libavformat，H.264 编解码与
    音视频播放全部进程内完成（无外挂 ffmpeg 进程）；自动探测 NVENC / VA-API /
    VideoToolbox，Raw/PNG 为全平台回退，独立 Media player / Codec lab。
- **v6 新增能力（渲染架构 / 画质 / 性能分析 / 第四后端）**
  - **FrameGraph 动态渲染管线**（参考 Filament）：`src/genesis/framegraph`
    提供资源句柄、pass 读写声明、编译期**无用 pass 裁剪**、拓扑排序、资源生命周期
    分析与**瞬时纹理池化（别名复用）**、显式 barrier 与 RP/FB 缓存；每帧按设置动态
    重建。内置 `shadow → scene → SSAO(+blur) → Bloom(bright+H/V blur) → composite
    → overlay` 图，新增 **FrameGraph + PBR models** 场景与 FrameGraph lab
    （pass/资源表、每 pass CPU 耗时、GraphViz DOT）。详见 [`docs/FRAMEGRAPH.md`](docs/FRAMEGRAPH.md)。
  - **PBR 扩展**：动态方向光**阴影贴图**（1024/2048、PCF、normal/depth bias）、
    深度重建式 **SSAO**（半球核 + 可分离高斯模糊）、HDR 软阈值 **Bloom**（亮部 +
    多级模糊 + 合成）、ACES/Reinhard/线性 tonemap 与 gamma/饱和度/暗角色彩管理；
    材质模型在 Lit(Cook-Torrance GGX) 之外新增 **Subsurface**（wrap 漫反射 +
    透射散射）、**Cloth**（Charlie sheen 绒面）与 **Unlit**，可在材质编辑器、
    Lua/JS RTTI 与场景 JSON（`"shading":"subsurface|cloth"` + `subsurface/sheen_*`）中使用。
  - **Tracy v0.14.1 Profiler**：vendored 客户端升级到 0.14.1，
    `-DGENESIS_ENABLE_TRACY=ON` / `./build.sh --tracy` 开启；`GS_ZONE_*` 对
    Engine 各阶段、ECS 全部子系统（动态名）、RenderSystem、FrameExecutor、
    **每个 FrameGraph pass** 全链路打点，含 FrameMark、plot 与消息；
    Profiler/Tracy 面板提供耗时总览、单帧/30/120 帧 PNG 截帧序列与连接指引。
    后端无关宏在 **GL/Vulkan/Metal/WebGPU** 与 macOS/Linux 均可编译。
    详见 [`docs/PROFILING.md`](docs/PROFILING.md)。
  - **WebGPU 第四后端：wgpu-native 桌面 + Dawn 原生 + Emscripten 浏览器**。同一套
    `src/genesis/rhi/webgpu` 源码用 `GS_WGPU_NATIVE / GS_WGPU_DAWN / __EMSCRIPTEN__`
    宏隔离厂商差异，覆盖缓冲/纹理/采样器/动态 UBO/渲染通道/compute/回读等 RHI 能力：
    - **桌面 wgpu-native**：`--backend webgpu`，SPIR-V 二进制拆分直通（combined-sampler
      与 clip-Y 改写），`scripts/fetch_webgpu.sh` 一键下载预编译库；lavapipe 全套件 96/0。
    - **Emscripten 浏览器 Demo**：`scripts/build_web.sh` 一键 stage 资产（~9MB MEMFS）+
      emcmake/emcc（emdawnwebgpu port、Asyncify、SDL2/zlib ports、`web/shell.html`），
      产物 `build-web/bin/genesis_demo.{html,js,wasm,data}`，`python3 -m http.server` 后用
      Chrome/Edge 打开；WGSL 由 naga 在主机构建期从同一 SPIR-V 生成。已用无头 Chromium +
      SwiftShader/WebGPU CDP 实测出帧（`window.__genesis.frames` 增长、无致命错误）。
    - **Dawn 原生**：`-DGENESIS_WEBGPU_DAWN=ON` + `cmake/FindDawn.cmake`，
      `scripts/fetch_dawn.sh` 拉取/构建 Dawn；Dawn 与浏览器走 WGSL + group3 动态 UBO
      承载 push constant（无厂商 Immediates 依赖）。
    - 配套 `assets/scenes/webgpu_showcase.scene.json` 与
      `assets/models/webgpu_validation.glb` 验证资产。绑定映射、构建 flags、CDP 验收与
      已知限制（无头合成层水平镜像、原生窗口 present 循环等）见 [`docs/WEBGPU.md`](docs/WEBGPU.md) §6/§7。

- **v7（v2 融合终极版）新增能力：关键帧动画 / 骨架与 Ragdoll / 3D 粒子 / 四后端全量加固**
  - **AnimationClip / AnimationPlayer**：多类型关键帧与 Position/Rotation/Scale/Value/Method 轨道、
    nearest/linear/cubic（含 `computeAutoTangents()` Catmull-Rom 自动平滑切线）、repeat/ping-pong/反向播放、事件、队列、crossfade 和跨循环边界精确根运动提取；clip/tree JSON 持久化。
  - **AnimationTree / 状态机**：`ClipNode`、`Blend2Node`、`Add2Node`、**`BlendSpace1DNode`（一维参数化混合空间）**、`StateMachineNode` 节点；支持 immediate/sync/at-end 过渡、优先级、reset、布尔条件/触发器、**浮点参数比较表达式（如 `speed >= 0.5`）**、**Any-State 通配符（`*`）** 与 Dijkstra 最短路 `travel()`。
  - **glTF 骨骼动画与 Ragdoll**：skins、inverse binds、clips、共享不可变 `ModelData` 的多实体独立 CPU 蒙皮（可见网格每帧单次瞬态上传，主场景与动态阴影共享同一流）、整体/子树物理布娃娃、刚体局部球窝约束（`BallJoint`）、冲量响应与平滑动画恢复；内置原创 16 关节人形 GLB 与 5 个动画片段。
  - **3D CPU 粒子系统**：固定 seed / 固定步长确定性池（高帧率子步精确保持 `local_coords` 位移）、point/sphere/surface/box/cone/ring 发射形状、burst/one-shot/prewarm、gradient/size curve、重力/阻尼/**三维旋度湍流场（Turbulence）**、**6 套内置特效预设（`Fountain`/`Fire`/`Smoke`/`Sparks`/`Snow`/`Magic`）**、`sweepSphere` 连续扫掠碰撞、bounce/friction；真实 3D 透明网格与粒子统一深度排序与合批绘制。
  - **专用编辑器与演示**：关键帧时间轴（DopeSheet 可视化）、当前骨骼姿态一键录制关键帧、状态机/`BlendSpace1D`/骨骼/Ragdoll 编辑器面板，以及含 6 大预设按钮与湍流控制的 3D 粒子编辑器；新场景 `--scene animation3d`（别名 `anim_showcase`）与 `--scene particles`（别名 `particle_showcase`），保留旧 `--scene animation`。
  - **多后端稳定性与窗口缩放根治**：
    - **Metal 启动黑屏与报错根治**：修正 SDL2 `SDL_WINDOW_METAL` 标志与 Retina HiDPI Drawable 同步、`D32_SFLOAT_S8_UINT` 深度采样 `Nearest` 过滤绑定、RenderPass 附件兼容性判定、帧信号量全路径平衡与原子化着色器生成；
    - **Vulkan 窗口 Resize 与同步修复**：支持动态缩放、最小化（`0x0`）安全挂起与恢复、按 Swapchain Image 索引分配 `render_finished` 信号量、`D32S8` 纯深度采样视图、Shadow Pass 仅位置顶点布局（0 条 `VK_LAYER_KHRONOS_validation` 警告/错误）以及帧外 `currentCommandBuffer()` 保护；
    - **FrameGraph / RenderTexture / WebGPU 缩放与呈现修复**：缩放销毁旧纹理时同步清理描述符集与 Framebuffer 缓存防止悬空指针，支持 macOS 原生 `CAMetalLayer` WebGPU 窗口呈现与缩放重配，消除 WGSL 双重 Y 翻转。
  - 详见 [`docs/ANIMATION.md`](docs/ANIMATION.md)、[`docs/PARTICLES.md`](docs/PARTICLES.md)、[`docs/METAL_VALIDATION.md`](docs/METAL_VALIDATION.md)。

- **v8 新增能力：视觉感知 / 引擎级音频 / 资产管线 / 核心热路径提速 / AI Native 场景工作台 / 可视化 Graph 流水线编辑器**
  - **MediaPipe 进程内视觉感知与双交互粒子动效（`src/genesis/vision/` + `--scene vision`）**：
    1. **进程内双核 AI 视觉引擎**：参考 `google-ai-edge/mediapipe`（`master`）最新 Tasks 计算图拓扑，内置零外部 Python/动态库依赖的**自研轻量级 TFLite 解释器（Apple Accelerate `cblas` 加速）**，进程内直接推理 **7 个官方 MediaPipe 模型**：人脸检测（BlazeFace 128×128）→ **478 点 3D 人脸网格 + 虹膜** → **52 路 ARKit 神经表情系数（Blendshapes）**；手掌检测（BlazePalm 192×192）→ **21 点 2D/3D 手部骨骼 + 左右手判别** → **8 类预设手势分类**；同时在 macOS 上支持一键切换原生 `Apple Vision.framework` 后端。
    2. **宽屏零失真与防误触状态机**：像素空间 `square_long` 仿射 ROI 对齐（解决 16:9 宽屏拉伸与跟丢闪烁）、各向同性像素几何不变量，以及带单眼观测门控、双阈值迟滞与独立冷却帧的 `ExpressionStateMachine`。
    3. **macOS 摄像头与两大交互粒子动效**：基于 `AVFoundation` 采集实时摄像头（无摄像头/无头模式自动回退 `1280×720` 实时合成演员），支持握拳坍缩/摊掌扩散手势粒子与张嘴烈焰/眨眼 SDF 音符表情粒子，在 **OpenGL / Vulkan / Metal / WebGPU** 四后端严格对齐（详见 [`docs/VISION.md`](docs/VISION.md)）。
  - **引擎级音频子系统与音画同步 3D 粒子工作台（`src/genesis/audio/` + `--scene audio`）**：
    1. **Godot `master` 架构音频核心**：实现 `AudioServer` 多级拓扑 DAG 总线路由（防环检测 + **严格 DAW Solo 隔离** + 两阶段前向引用 JSON 布局持久化）、**17 种数学标定立体声 DSP 效果器**以及 `AudioStreamWAV` / `AudioStreamMP3`（`minimp3_ex` 无缝循环解码）/ `AudioStreamGenerator`；
    2. **1D/2D/3D 空间声学与音画同步 3D 粒子舞台**：支持 `AudioStreamPlayer` / `2D` / `3D` 与 `AudioListener2D/3D` ECS 组件，双声道正交功率谱 FFT + 自适应节拍检测同帧零滞后驱动 **6 组 3D 柔光粒子系统**、32 根环形发光频谱柱与节拍冲击波，配套 4-Tab ImGui DAW 面板并在四后端对齐运行（详见 [`docs/AUDIO.md`](docs/AUDIO.md)）。
  - **参考 Godot `master` 的引擎级资产管线与 FileSystem / Import 工作台（`src/genesis/assets/` + `--scene asset_pipeline`）**：
    1. **两大类资产管线**：支持 **任意文件（`AnyFile`：`Keep` / `RawBytes` `.graw` / `TextFile` `.gtxt`）** 与 **引擎可导入文件（`EngineImportable`：图像 `Texture2DArray`/`Texture3D`/`Cubemap`/`AtlasTexture`/`BitMap`、序列帧 `SpriteSequence`、3D 场景 `Scene3D`/`MeshLibrary`、音频 `AudioStream`、视频 `VideoStream`、字体 `FontSDF`、脚本/着色器/材质/包/高斯泼溅等）**；
    2. **动态目录挂载、外部文件接入与零破坏热重载**：支持运行时 `mountRoot` 切换任意新根路径、`registerExternalFile` 外部文件原位 `ext://` 挂载或拷入、`<file>.import` JSON 侧车、`.gdignore`、纳秒 `mtime` + 内容哈希与子文件依赖级联自动重导入，以及四后端原生多层 GPU 纹理上传与全部 24 个内置场景覆盖审计（详见 [`docs/ASSET_PIPELINE.md`](docs/ASSET_PIPELINE.md)）。
  - **全链路热路径性能优化（P1–P8）**：`ModelData::flattenedNodes()` 惰性缓存、带内容指纹的线程安全模型零拷贝共享缓存、骨骼拓扑预计算与静止脏跳过、`ECS::TransformSystem` 层级版本号缓存、`PhysicsSystem` $O(1)$ 刚体索引与保守扫掠 AABB 粗筛、`PipelineKey` 着色器内容哈希、`FrameGraph` 节点对象池与 `FrameExecutor` 跨帧草稿缓冲、管线/VB/IB 绑定去重及 `PipelineGraph` 瞬态 RT 生命周期 Ping-Pong 复用；优化前后 4 后端黄金图逐像素 `0.00000 / 255` 零误差。
  - **AI Native 对话式场景生成工作台（`--scene ai_studio`）**：自动对接本机 TTADK `llmbox/gpt-6.1-sol`（支持 Codex `/responses` SSE 流式与 `/v1/chat/completions` 双协议及 TLS 连接池复用），在内置中英双语 Chat UI 中输入场景描述即可在独立无竞争后台线程生成完整 **Schema v2 `.scene.json` 场景资产**并立即加载渲染；支持多轮增量微调与 ECS 世界反向导出。
  - **可视化拖拽式 Graph 流水线编辑器（`--scene graph_studio`）**：12 类渲染/后处理节点与 6 类类型化端口，支持从组件库 **Drag & Drop 拖入画布**、贝塞尔端口连线、自动防环与死节点裁剪、节点内实时 GPU 渲染缩略图、`[S]` 单节点 Solo 全屏调试、4 套管线预设与 `.graph.json` 持久化，四大后端严格对齐（详见 [`docs/ENGINE_OPTIMIZATION_PLAN.md`](docs/ENGINE_OPTIMIZATION_PLAN.md)、[`docs/OPTIMIZATION_AND_V8_REPORT.md`](docs/OPTIMIZATION_AND_V8_REPORT.md)）。
  - **Godot 4 风格独立 3D / 2D / VFX 场景编辑器（`editor/` → `build/bin/genesis_editor`）**：
    1. **严格源码隔离与 100% 单源复用**：全部编辑器代码位于独立目录 `editor/`，单向依赖 `GenesisEngine` 公共 API；`FileSystem` 与 `Import` 面板 100% 直连 `engine.assets()`，场景保存/加载 100% 复用引擎原生 Schema v2 `.scene.json`（`Scene::saveToText / loadFromText` + 顶层 `"editor"` 扩展元数据），`Pipeline` 页签直连 `engine.render().pipelineGraph()`，底部 `AI Copilot` 直连 `Genesis::AI::AiSceneGenerator`；
    2. **全量组件动态编辑与零污染材质工作流**：支持 **19 种 ECS 组件**（不含固定的 `Transform`）动态 `+ Add Component...` 与标题栏右侧红色 **`[X]` 一键移除**（含 JSON 快照无损 Undo/Redo），完整支持 **6 种程序化基础几何体**（`Box / Sphere / Cylinder / Capsule / Plane / Torus`）、独立材质克隆与 PBR 5 大纹理槽位拖拽/下拉赋图；左侧 `Scene` 树支持 17 类节点创建、防环改父级及每行右对齐 `[眼睛 visible]` / `[锁 locked]` 控制；
    3. **双缓冲离屏视口、确定性 VFX 时间轴与 `.gpkg` 全闭环打包**：`3D` 视口采用独立 `EditorCamera3D` + 离屏 `HDR -> ACES Tonemap -> LDR` 双缓冲与 94px 屏幕恒定尺寸 Gizmo，`2D` 视口提供像素标尺画布，底部 `VFX Timeline` 支持 0~30s 确定性时间轴 Scrubbing；支持 2D+3D 混合场景一键零报错导出标准 `GENPKG01` `.gpkg`（含 1:1 复刻原版 `3d particles` 的 `assets/packages/particles_replica.gpkg`），可在 `GenesisDemo` 的 `Asset Package Browser` 中直接加载还原或重导回编辑器二次编辑（详见 [`docs/EDITOR.md`](docs/EDITOR.md)、[`docs/PARTICLE_SCENE_REPLICATION.md`](docs/PARTICLE_SCENE_REPLICATION.md)、[`docs/EDITOR_MAC_ACCEPTANCE.md`](docs/EDITOR_MAC_ACCEPTANCE.md)）。

## 效果展示

**同一场景在三个后端上的渲染结果**（自动化测试中三端逐像素比对，差异 0/255）：

![OpenGL / Vulkan / Metal](docs/images/demo/three_backends.png)

<table>
<tr>
<td width="50%"><b>材质实时编辑 + 实时预览</b><br>材质编辑器修改 Gold 的粗糙度与颜色，预览窗（CommandBuffer 渲染到纹理）与场景中所有使用该材质的物体同步变化<br><img src="docs/images/demo/material_live_edit.gif" alt="material editor"></td>
<td width="50%"><b>CommandBuffer 自定义渲染管线</b><br>用户命令缓冲构建整帧：scene → HDR RT → tonemap → edge → backbuffer，画中画为原图，随后切到分屏对比；左侧为渲染到纹理的安防摄像头<br><img src="docs/images/demo/custom_pipeline.gif" alt="custom pipeline"></td>
</tr>
<tr>
<td width="50%"><b>SDF 文字（2D + 3D）</b><br>2D 文字字号实时变化并带描边，字号阶梯展示同一 SDF 图集的缩放清晰度；场景中为旋转的 3D 世界文字与实体标签<br><img src="docs/images/demo/sdf_text.gif" alt="sdf text"></td>
<td width="50%"><b>纯 Lua（RTTI）搭建的场景</b><br><code>assets/scripts/scene_builder.lua</code> 只通过反射接口创建相机、灯光、HDR 环境、材质、网格、glTF 模型、3D 标签和 HUD 命令缓冲<br><img src="docs/images/demo/lua_rtti_scene.gif" alt="lua scene"></td>
</tr>
</table>

| 功能截图（Metal） | |
|---|---|
| ![material](docs/images/features/mtl_showcase_material.png) | ![commandbuffer](docs/images/features/mtl_showcase_commandbuffer.png) |
| 材质编辑器 | CommandBuffer 实验室（渲染到纹理、后处理、管线控制） |
| ![inspector](docs/images/features/mtl_showcase_inspector.png) | ![lua cb](docs/images/features/mtl_commandbuffer_none.png) |
| 反射 Inspector | Lua CommandBuffer 示例（RT 显示器 + 画中画 + HUD） |

GL / Vulkan 的同组截图见 [`docs/images/features/`](docs/images/features)，headless 能力图（PBR 网格、色调映射、IBL、模型导入）见 [`docs/images/`](docs/images)。
上面的动图由 demo 自己录制：`genesis_demo --backend metal --tour --record frames/`（固定时间步逐帧截图，见下文参数），再用 ffmpeg 合成。

## v4 新增功能

| Physics lab | Cascade mini-game |
|---|---|
| ![physics](docs/images/v4/gl_physics.png) | ![game](docs/images/v4/gl_game.png) |
| 刚体 / 球盒平面胶囊 / 铰链 / 触发器 + 独立功能页 | `.gpkg` 运行时加载 + JS 玩法脚本 + 物理小游戏 |
| **Asset package browser** | **Gaussian splat lab** |
| ![package](docs/images/v4/gl_package.png) | ![gaussian](docs/images/v4/gl_gaussian.png) |
| scene / 材质 / 三端 shader / 贴图 / 脚本 / 配置 | 3DGS PLY、深度排序、屏幕空间高斯泼溅 |

## v5 新增功能

| Animation lab | Ray tracing lab |
|---|---|
| ![animation](docs/images/v5/gl_animation.png) | ![rt](docs/images/v5/gl_raytracing.png) |
| 2D 序列帧 + 3D compute 顶点动画 | 跨后端 GPU compute 光线追踪（阴影 + 反射） |
| **Media player (libavcodec)** | **Encoder / Decoder lab** |
| ![media](docs/images/v5/gl_media.png) | ![codec](docs/images/v5/gl_codec.png) |
| 进程内 H.264/AAC 解码 + SDL 音频播放 | Raw/PNG/H.264（libavcodec）+ 硬件编码器探测 |
| **Engine APIs (4)** | |
| ![apis](docs/images/v5/gl_apis.png) | |
| Rendering / Compute / RayTracing / EncoderDecoder | |

## v6 新增功能（FrameGraph / PBR 扩展 / Tracy Profiler / WebGPU 第四后端）

| FrameGraph & PBR lab (Metal) | Subsurface / Cloth PBR & Material editor (Vulkan) |
|---|---|
| ![framegraph](docs/images/v6/metal_framegraph.png) | ![subsurface_cloth](docs/images/v6/vulkan_subsurface_cloth.png) |
| Filament 风格动态渲染图（`shadow → scene → SSAO → Bloom → composite`）、无用 Pass 裁剪与瞬态池化 | 次表面透射（Subsurface/Wax）、绒面光泽（Cloth/Velvet）材质球阵与实时材质预览编辑器 |
| **Profiler / Tracy v0.14.1 lab (Metal)** | **WebGPU 第四后端验证场景 (wgpu-native / Metal)** |
| ![profiler](docs/images/v6/metal_profiler.png) | ![webgpu](docs/images/v6/webgpu_showcase.png) |
| 全链路 CPU/Pass 耗时监控、Tracy v0.14.1 客户端接入与单帧/序列帧录制 | `wgpu-native` v29 原生窗口呈现（同步支持 Emscripten HTML5 浏览器端 WebGPU） |

## v7 新增功能（关键帧 / 动画树与状态机 / glTF 骨骼蒙皮与 Ragdoll / 3D 粒子系统）

| Animation3D / Skeleton / Ragdoll editor (Metal) | 3D Particle editor & 6 Presets (Metal) |
|---|---|
| ![metal_anim3d](docs/images/v7/metal_animation3d.png) | ![metal_particles](docs/images/v7/metal_particles.png) |
| 共享模型多实例独立 CPU 蒙皮、状态机/`BlendSpace1D`/`Add2`、可视化关键帧时间轴与物理 Ragdoll | 确定性 3D 粒子池、6 套一键预设、三维旋度湍流场、`sweepSphere` 碰撞反弹与透明深度遮挡合批 |
| **Skeletal Skinning & Dynamic Shadows (Vulkan)** | **Deterministic 3D Particles (WebGPU)** |
| ![vulkan_anim3d](docs/images/v7/vulkan_animation3d.png) | ![webgpu_particles](docs/images/v7/webgpu_particles.png) |
| Vulkan 后端独立实例蒙皮流（主场景与动态阴影共享单次瞬态缓冲上传） | WebGPU 后端运行同一套 3D 粒子碰撞、局部坐标跟随与透明网格统一深度排序 |

## v8 新增功能（MediaPipe 视觉感知引擎 / macOS 实时摄像头 / 手势与表情双粒子动效）

| 手掌握拳粒子聚拢 (`Closed_Fist`, Metal) | 手掌摊开粒子扩散 (`Open_Palm`, Metal) |
|---|---|
| ![fist gather](docs/images/vision_photo_fist_gather.png) | ![palm scatter](docs/images/vision_photo_palm_scatter.png) |
| 真实照片经进程内 7 模型 MediaPipe 识别 `Closed_Fist`，向心漩涡力场坍缩为掌心白炽金核（`r=0.03`） | 真实照片识别 `Open_Palm` 与 21 关节骨骼，释放径向冲击波舒展为星云粒子场（`r=0.30`） |
| **人脸张嘴向上喷火 (`Mouth Fire`, Metal)** | **人脸眨眼飘出音符 (`Blink Notes`, Metal)** |
| ![mouth fire](docs/images/vision_face_fire_breath.png) | ![blink notes](docs/images/vision_face_blink_notes.png) |
| `jawOpen` 双阈值迟滞触发口部中心向上升腾的黑体色温渐变火焰羽流与飞溅火星 | 眨眼上升沿触发 `256×256` 高清 SDF 音符图集（`♪♫♬✦`）旋转摇摆上升，持续闭眼冷却防刷屏 |
| **真实人像 478 面部网格 + 21 手骨 + 表情火焰 (Metal)** | **四后端严格对齐双效舞台 (WebGPU)** |
| ![portrait](docs/images/vision_photo_portrait_landmarks.png) | ![webgpu combo](docs/images/vision_studio_combo_wgpu.png) |
| 像素空间 `square_long` 零失真对齐，单图同步检出 478 点面部网格、52 路 Blendshapes 与手骨 | OpenGL / Vulkan / Metal / WebGPU 四后端共享同一套 `CommandBuffer` 粒子管线（舞台均差 `0.0000/255`） |
| **Audio Reactive Studio & DAW 混音工作台 (Metal)** | **四后端音画同步 3D 粒子与频谱舞台 (WebGPU)** |
| ![audio metal](docs/images/audio_studio_mtl.png) | ![audio webgpu](docs/images/audio_studio_wgpu.png) |
| Godot 风格 5 总线 DAG + 17 种 DSP 特效 + 内置/外部 MP3 拖拽加载，同帧驱动 1,400+ 颗 3D 粒子 | OpenGL / Vulkan / Metal / WebGPU 四后端一致呈现 32 段 3D 环形发光频谱柱、峰值帽与多普勒声源轨道 |
| **纯享 3D 音画同步等离子粒子喷泉与冲击环 (`--no-ui`)** | **Sub-Bass 重低音瞬态爆发舞台 (`Deep Bass Reactor`)** |
| ![audio stage](docs/images/audio_stage_particles.png) | ![audio bass](docs/images/audio_studio_bass_groove.png) |
| 双声道正交 FFT 六频段包络与谱通量节拍检测驱动中央等离子喷泉、地面冲击环与穹顶星芒 | 切换内置重低音 MP3 预设实时激发高频次节拍冲击环与 1,650+ 颗柔光粒子脉冲爆发 |
| **独立编辑器 `Genesis Editor` 3D+2D 工作台 (Metal)** | **1:1 复刻原版 `3d particles` 二次编辑 (Metal)** |
| ![editor 3d](docs/images/editor/editor_3d_workspace.png) | ![editor particles](docs/images/editor/editor_particles_replica.png) |
| Godot 4 风格分区布局：左侧层级树 `[眼]/[锁]` 与 `res://` 资产树、中央离屏 HDR→LDR 视口 + 94px Gizmo、右侧全组件 `[X]` 移除、底部确定性 VFX 时间轴 | 重导入 `particles_replica.gpkg` 后完整还原碰撞喷泉、双遮挡柱、局部正弦拖尾与世界空间自旋粒子环 |
| **独立编辑器 `Pipeline` 可视化渲染管线工作区** | **编辑器导出的 `.gpkg` 在 `GenesisDemo` 零报错加载运行** |
| ![editor pipeline](docs/images/editor/editor_pipeline_graph.png) | ![demo gpkg](docs/images/editor/demo_loaded_particles_gpkg.png) |
| 直接接入 `engine.render().pipelineGraph()` 编辑 Shadow / PBR / SSAO / Bloom / Tonemap 节点拓扑 | 通过 `GenesisDemo` 的 `Asset package browser` 或 `--package` 直接加载运行编辑器导出的标准 `GENPKG01` 包 |

## 快速开始

```bash
# Linux: 可选依赖（容器内无 dev 头文件时）
scripts/fetch_deps.sh            # SDL2 / Vulkan headers + V8 (libnode)，写入 ../deps/prefix
scripts/fetch_lavapipe.sh        # 可选：容器无 Vulkan ICD 时启用软件 Vulkan
./build.sh                       # 自动探测 ../deps/prefix
./build.sh --test                # OpenGL + Vulkan + 跨后端逐像素比对

# macOS
xcode-select --install
brew install cmake sdl2 pkg-config ffmpeg  # 实时视频需要 FFmpeg 开发库
# 可选：LunarG Vulkan SDK（MoltenVK + validation layers）；重新生成着色器需 glslang + spirv-cross

# Linux (Ubuntu 22.04)
sudo apt-get install -y build-essential cmake libsdl2-dev zlib1g-dev
sudo apt-get install -y libvulkan-dev mesa-vulkan-drivers xvfb   # 可选 Vulkan

./build.sh                     # Release，当前平台可用的全部后端 → build/bin/
./build.sh --test              # 构建 + 全部测试（GL/VK + 跨后端像素比对）
./build.sh --test --validation # 同上，打开 Vulkan layer / GL 错误检查 / Metal 校验
./build.sh --demo metal        # 构建并运行 demo（gl | vulkan | metal）
./build.sh --no-js             # 不链接 V8（仅 Lua）
./build.sh --tracy             # 启用 Tracy v0.14.1 客户端（见 docs/PROFILING.md）

# WebGPU 第四后端（支持桌面原生 Metal/Vulkan 与纯 H5 浏览器双模式）
scripts/fetch_webgpu.sh        # 如未预置 wgpu-native，可一键下载预编译库
./build.sh                     # 自动探测 wgpu-native 并默认启用 --backend webgpu
./build/bin/genesis_demo --backend webgpu --scene webgpu

# 纯 H5 浏览器端 WebGPU（Emscripten + emdawnwebgpu + WASM）
./scripts/build_web.sh         # 输出至 build-web/bin/genesis_demo.{html,js,wasm,data}
cd build-web/bin && python3 -m http.server 8080   # 浏览器打开 http://localhost:8080/genesis_demo.html

./build.sh --shaders           # 重新生成全部 shader 的 GLSL/SPIR-V/MSL 产物（需 glslangValidator + spirv-cross）
scripts/verify_all.sh           # Linux：CPU/GL/Vulkan/WebGPU 全套件、selftest 与截图
scripts/verify_macos.sh         # macOS：Metal 测试、两个新场景与原生呈现验收说明
```

> 重新生成着色器工具：`sudo apt-get install -y glslang-tools spirv-cross`（或 `scripts/fetch_shader_tools.sh`）。
> 无显示器的容器可使用 `xvfb-run` 与 lavapipe（`scripts/fetch_lavapipe.sh`，或发行版 `mesa-vulkan-drivers` 自带 `/usr/share/vulkan/icd.d/lvp_icd.*.json`）。

## 独立编辑器（Genesis Editor）

独立编辑器源码全部位于 [`editor/`](editor)（构建选项 `-DGENESIS_BUILD_EDITOR=ON` 默认开启，产物为 `build/bin/genesis_editor` 与测试套件 `build/bin/genesis_editor_tests`），单向依赖 `GenesisEngine` 公共 API，100% 复用 `AssetPipeline`、Schema v2 `.scene.json`、`PipelineGraph` 与 `AiSceneGenerator`。

```bash
# 1. 启动 Godot 4 风格独立编辑器（支持 metal | gl | vulkan | webgpu 四大后端）
./build/bin/genesis_editor --backend metal
./build/bin/genesis_editor --backend metal --workspace studio  # 离线模板
./build/bin/genesis_editor --backend metal --workspace agent   # 多轮生成、修改与试玩
./build/bin/genesis_editor --backend metal --workspace center  # 游戏库

# 2. 打开指定 Schema v2 场景，或将 .gpkg 资产包逆向重导回编辑器继续二次编辑
./build/bin/genesis_editor --backend metal --scene assets/scenes/particles_replica.scene.json
./build/bin/genesis_editor --backend metal --import-package assets/packages/particles_replica.gpkg

# 3. 一键构建 1:1 复刻版原版 3d particles 场景并导出标准 GENPKG01 资产包
./build/bin/genesis_editor --make-particles-replica assets/packages/particles_replica.gpkg

# 4. 在原版 GenesisDemo 中加载编辑器导出的 .gpkg 运行验收
./build/bin/genesis_demo --backend metal --scene package --package assets/packages/particles_replica.gpkg

# 5. 运行独立编辑器单元测试与四后端端到端自检
./build/bin/genesis_editor_tests
for b in metal gl vulkan webgpu; do ./build/bin/genesis_editor --backend "$b" --selftest; done
```

| 编辑器参数 / 操控 | 说明 |
|---|---|
| `--backend metal\|gl\|vulkan\|webgpu` | 选择渲染后端（macOS 默认 `metal`） |
| `--assets DIR` | 挂载项目 `res://` 资产根目录（默认自动定位 `assets/`） |
| `--scene FILE.scene.json` | 启动时直接打开 Schema v2 场景文件 |
| `--import-package FILE.gpkg` / `--export-package OUT.gpkg` | 导入 `.gpkg` 二次编辑，或将当前混合 2D+3D 场景直接打包导出 |
| `--make-particles-replica OUT.gpkg` | 无头生成 1:1 原版 `3d particles` 复刻工程与 `.gpkg` 资产包 |
| `--workspace 3d\|2d\|pipeline\|game\|studio\|agent\|center` | `game` 试玩，`studio` 与 `agent` 是 AI Game Studio 的两种模式，`center` 打开 Game Center |
| `--new-game DIR` / `--game-template ID` / `--game-prompt TEXT` | 在新目录生成游戏并打开；模板和离线描述可选 |
| `--selftest` / `--headless` / `--frames N` / `--screenshot out.png` | 自动化端到端自检与无头截帧导出 |
| **3D 视口相机与快捷键** | **右键按住 + `WASD/QE`** 原地环视与自由漫游（`0.15°/px` 正向 Y 轴，`Shift` 加速）；悬停视口按 **`↑/↓/←/→` + `PageUp/PageDown`** 免按鼠标平移推进；**中键 / `Alt+左键`** 轨道环绕；`Q/W/E/R` 切换选择/移动/旋转/缩放 Gizmo；`X` 切换 World/Local；`F` 聚焦；`Cmd+Z/Y` 撤销重做；`Cmd+S` 保存；`Cmd+E` 导出 `.gpkg` |

完整架构设计、动态 ECS 组件 `[X]` 增删机制、1:1 粒子场景手工复刻步骤与 macOS 验收清单见 [`docs/EDITOR.md`](docs/EDITOR.md)、[`docs/PARTICLE_SCENE_REPLICATION.md`](docs/PARTICLE_SCENE_REPLICATION.md)、[`docs/EDITOR_MAC_ACCEPTANCE.md`](docs/EDITOR_MAC_ACCEPTANCE.md)。

## Demo

```bash
./build/bin/genesis_demo --backend metal                       # GLB PBR 查看器（默认）
./build/bin/genesis_demo --backend vulkan --scene showcase     # C++ showcase 场景 + 材质编辑器
./build/bin/genesis_demo --backend metal --scene result --model '/path/to/new model.glb'
./build/bin/genesis_demo --backend metal --scene lua           # 完全由 Lua(RTTI) 搭建的场景
./build/bin/genesis_demo --backend gl --scene commandbuffer    # Lua CommandBuffer / 自定义管线示例
./build/bin/genesis_demo --lab custom                          # 打开 CommandBuffer 实验室并启用自定义管线
./build/bin/genesis_demo --script my_scene.lua                 # 挂载任意 Lua 脚本（start/tick）
./build/bin/genesis_demo --scene animation3d --lab animation3d  # 关键帧/骨架/状态机/ragdoll
./build/bin/genesis_demo --scene particles --lab particles      # 独立 3D 粒子验证场景
./build/bin/genesis_demo --scene video_sprite                   # 视频、规则图集、清单与世界空间序列帧
./build/bin/genesis_editor --scene assets/scenes/video_sprite_showcase.scene.json --workspace game
./build/bin/genesis_editor --backend metal --headless --workspace 3d --benchmark 180  # 可追加 --benchmark-legacy-main 对照
./build/bin/genesis_demo --backend metal --scene vision         # macOS 摄像头 + MediaPipe 手势/表情粒子特效工作台
./build/bin/genesis_demo --backend webgpu --scene vision --vision-effect both --vision-photo portrait
./build/bin/genesis_demo --backend metal --scene audio          # Godot 风格音频系统 + DAW 混音台 + 3D 音画同步粒子舞台
./build/bin/genesis_demo --backend vulkan --scene audio --audio assets/audio/neon_pulse.mp3
```

| 参数 | 说明 |
|---|---|
| `--backend gl\|vulkan\|metal\|webgpu` | 渲染后端（默认 gl；macOS 默认同时启用 OpenGL / Vulkan / Metal / WebGPU 四后端） |
| `--scene result\|audio\|vision\|framegraph\|webgpu\|showcase\|lua\|commandbuffer\|physics\|game\|gaussian\|package\|animation\|animation3d\|particles\|raytracing\|media\|video_sprite\|empty` | 初始场景（默认 result；`audio` 为引擎音频系统 + DAW 混音器 + 3D 音画同步粒子工作台，`vision` 为摄像头 + MediaPipe 视觉粒子动效工作台，`animation3d` 为关键帧/骨架/ragdoll，`particles` 为 3D 粒子；菜单 Scene 可切换） |
| `--splat PATH` | 加载 PLY、SPLAT 或 SPZ，默认进入 Gaussian 场景 |
| `--gaussian-compute auto\|cpu\|gpu` | 选择点云投影和排序路径。默认自动选择，强制 GPU 失败时截图命令返回非零 |
| `--audio FILE.mp3\|FILE.wav` | `--scene audio` 启动时直接加载指定的外部或内置 MP3/WAV 音频文件 |
| `--audio-preset 0..6` | `--scene audio` 选择内置音源预设（电子合成波 MP3 / 水晶环境 MP3 / 重低音 MP3 / 3D 风铃 MP3 / WAV / 程序化合成器） |
| `--vision-effect gesture\|face\|both` | `--scene vision` 的特效模式：手势握拳聚拢/摊掌扩散、人脸张嘴喷火/眨眼飘音符、或双效同开 |
| `--vision-source auto\|camera\|photo\|synthetic` | `--scene vision` 的输入源：自动（优先 Mac 摄像头并支持无阻塞回退）、强制摄像头、真实照片集、实时合成演员 |
| `--vision-photo fist\|palm\|four\|victory\|pointing\|thumb_up\|portrait\|lenna\|FILE` | 选择内置真实照片预设或任意本地图片路径进行神经网络推理验证 |
| `--vision-backend mediapipe\|apple` | 切换进程内 7 模型 MediaPipe TFLite 引擎或 macOS 原生 `Apple Vision` 后端 |
| `--model FILE.glb\|FILE.gltf` | result 场景的初始模型；支持含空格的路径 |
| `--lab model\|material\|commandbuffer\|custom\|text\|inspector\|physics\|gaussian\|package\|game\|animation\|animation3d\|particles\|raytracing\|media\|codec\|apis\|framegraph\|profiler` | 启动时打开的功能面板 |
| `--package FILE.gpkg` | 指定 `--scene package` / `game` 使用的资源包 |
| `--script FILE.lua\|FILE.js` | 额外挂载一个脚本实体（按扩展名选择 Lua / JS） |
| `--screenshot out.png` / `--frames N` | 渲染若干帧后截图退出（含 UI） |
| `--fixed-dt SECONDS` | 用固定时间步推进动画、物理与粒子，便于确定性截图/回归 |
| `--showcase DIR` | headless 生成一组能力证明图 |
| `--validation` | 打开后端校验 |
| `--selftest` | 自动遍历全部场景、面板与交互路径后退出（有错误则非零退出码） |
| `--tour` | 约 16 秒的自动功能演示（材质实时编辑 → 自定义管线 → SDF 文字 → Lua 场景） |
| `--record DIR [--record-fps F]` | 以固定时间步把每帧保存为 `DIR/frame_NNNN.png`（配合 `--tour` 录制演示） |
| `--width/--height`、`--headless`、`--no-ui`、`--no-script`、`--asset-dir` | 常规选项 |

界面入口（菜单 Windows）：**Engine**（后端/设备/统计/截图）、**Render settings**（反射生成）、**Hierarchy / Inspector**（反射编辑任意组件）、**Material editor**（材质库、实时预览、参数、纹理槽、指定给实体）、**CommandBuffer lab**（渲染到纹理的安防摄像头、后处理、自定义管线效果链/画中画/分屏）、**SDF text lab**（2D/3D 文字）、**Physics lab**（暂停/单步/重力/求解迭代、碰撞体调试、生成刚体、接触列表）、**Gaussian splat lab**（PLY 加载、尺寸/透明度/排序/裁剪 + 统计）、**Asset package browser**（运行时加载 `.gpkg`、查看 manifest/文件、载入场景）、**Cascade game**（小游戏入口/重开）、**Animation lab**（2D 序列帧 + 3D compute 顶点动画）、**Animation3D / Skeleton / Ragdoll editor**（关键帧、轨道、状态机、骨骼与布娃娃）、**3D Particle editor**（发射器、曲线、碰撞与统计）、**Ray tracing lab**（GPU compute 光线追踪）、**Media player**（libavcodec 进程内视频 + SDL 音频播放）、**Encoder / Decoder lab**（硬件能力探测 + Raw/PNG/H.264 编解码）、**Engine APIs (4)**（四大 API 能力总览）、**Lua / JS console**（双语言示例片段）、Log、Controls。
快捷键：拖拽左键环绕、滚轮缩放、F1 UI、F2 着色模型、F3 线框、F4 IBL、F5 自定义管线、F6 下一个后处理、ESC 退出。

**GLB PBR 查看器**：保留四个材质参考球，场景中一次展示一个目标模型。
在 **GLB model / Transform** 下拉框分别选择 `result.glb` / `result (1).glb`；
使用 **Browse...**、路径输入或将文件拖入窗口来加载新的 GLB/glTF。
拖拽 Position / Rotation / Scale 数值即可调整整个目标；支持统一缩放、自动取景和复位落地。
加载失败保留当前模型，同一文件再次选择会复用资源并保留 Transform。
操作说明、工程审查和回归结果见 [`docs/GLB_VIEWER.md`](docs/GLB_VIEWER.md)。

## 脚本示例（纯 RTTI）

```lua
function start()
  local cam = world:create("Camera")
  cam:add("Camera").fov = 50
  cam:add("CameraController").distance = 8

  local sun = world:create("Sun"):add("Light")
  sun.type = "directional"; sun.intensity = 3.5
  world:create("Sky"):add("Environment").hdr = asset("textures/sky_equirect.hdr")

  local gold = renderer:createMaterial("gold")
  gold.base_color = color(1.0, 0.76, 0.33); gold.metallic = 1; gold.roughness = 0.2
  local ball = world:create("Ball")
  ball:setMesh(renderer:createMesh("sphere", 1.0), gold)
  local label = ball:add("Text")
  label.text = "gold"; label.offset = vec3(0, 0.8, 0)

  hud = CommandBuffer.new("hud")
  renderer:addCommandBuffer("overlay", hud)
end

function tick(dt)
  hud:clear()
  hud:drawText(string.format("%s  %.0f fps", engine.backend, engine.fps), 20, 20, 24, color(1, 1, 1))
end
```

JavaScript 使用同一套 RTTI（`obj.prop` / `obj.method(...)`）：

```js
function start(id) {
  const m = renderer.createMaterial("js gold");
  m.base_color = color(1.0, 0.76, 0.33, 1.0); m.metallic = 1; m.roughness = 0.2;
  const e = world.create("Ball");
  e.setMesh(renderer.createMesh("sphere", 1.0), m);
  const rb = e.add("RigidBody"); rb.type = "dynamic";
  const col = e.add("Collider"); col.shape = "sphere"; col.radius = 0.5;
}
function tick(dt, id) {
  if (input.keyPressed("space")) physics.applyImpulse(world.find("Ball"), vec3(0, 8, 0), vec3(0, 1, 0));
}
```

更多：`assets/scripts/scene_builder.lua`（完整场景）、`assets/scripts/commandbuffer_demo.lua`（渲染到纹理 + 自定义管线）、
`assets/packages/cascade_src/scripts/cascade.js`（完整小游戏），在 demo 的 Lua / JS console 中还可运行内置示例片段。

## 架构

```
editor / demo / tests   GenesisEditor (Godot 4-style 3D/2D/VFX Studio) · GenesisDemo · GenesisTests
Engine                  input → UI → device.beginFrame → world.update → render → endFrame
ECS · Script(Lua 5.4 + JS/V8 + 通用 RTTI 绑定) · Reflection · UI(ImGui on RHI + Inspector) · Text(SDF)
Physics           RigidBody · Collider(sphere/box/plane/capsule) · HingeJoint · 顺序冲量求解器
Scene/Package     JSON scene loader · .gpkg 运行时挂载/解包 · 材质文件 · 三端 shader
Renderer          RenderSystem · FrameExecutor(Forward/Custom) · CommandBuffer · Material
                  RenderTexture · FrameAllocator(动态 UBO 环) · PipelineCache · IBL
Resource          glTF/GLB · FBX · OBJ · stb_image · 程序化网格 · AssetPackage(.gpkg)
Gaussian          PLY / SPLAT / SPZ · CPU / GPU 投影与深度排序 · 各向异性高斯泼溅
RHI               OpenGL 4.1 core │ Vulkan 1.1 (MoltenVK) │ Metal (Obj-C++/MSL)
Platform          SDL2 窗口/输入/计时        Foundation: math / log / file
```

| 文档 | 内容 |
|---|---|
| [`架构设计文档.md`](架构设计文档.md) | **完整架构**：分层、类关系图、帧时序、三后端约定、材质/CommandBuffer/RTTI/文字/UI 设计、demo 入口、问题根因与修复 |
| [`ARCHITECTURE.md`](ARCHITECTURE.md) | 英文概要 |
| [`docs/BUILD.md`](docs/BUILD.md) | 构建、依赖、着色器生成、校验环境 |
| [`docs/METAL_VALIDATION.md`](docs/METAL_VALIDATION.md) | Metal 源码修复说明与 macOS 原生呈现/交互验收入口 |
| [`docs/TEST_REPORT.md`](docs/TEST_REPORT.md) | 本机编译运行与测试报告 |
| [`docs/VERIFICATION.md`](docs/VERIFICATION.md) | 每项能力的验证方法与效果图 |
| [`docs/PBR.md`](docs/PBR.md) | PBR / IBL 数学（Cook-Torrance、材质模型、阴影/SSAO/Bloom 扩展） |
| [`docs/FRAMEGRAPH.md`](docs/FRAMEGRAPH.md) | **v6** FrameGraph 动态渲染管线：编译/裁剪/资源池、引擎接入、demo 与测试 |
| [`docs/PROFILING.md`](docs/PROFILING.md) | **v6** Tracy v0.14+ 集成、全链路 Zone、headless capture、截帧序列、macOS/多后端说明 |
| [`docs/WEBGPU.md`](docs/WEBGPU.md) | **v6** WebGPU(wgpu-native) 后端：构建、SPIR-V 直通、绑定约定、验证资产与状态 |
| [`docs/ASSET_PACKAGES.md`](docs/ASSET_PACKAGES.md) | `.gpkg` 格式、离线制作、scene/材质/三端 shader/脚本/配置、运行时挂载 |
| [`docs/JS_SCRIPTING.md`](docs/JS_SCRIPTING.md) | V8 集成、与 Lua 的能力对齐、API、示例、限制 |
| [`docs/PHYSICS.md`](docs/PHYSICS.md) | 刚体/碰撞体/接触求解/铰链/触发器、Physics lab、测试 |
| [`docs/GAUSSIAN_SPLATTING.md`](docs/GAUSSIAN_SPLATTING.md) | 3DGS 实现、限制与后续扩展路线 |
| [`docs/BACKEND_COMPATIBILITY.md`](docs/BACKEND_COMPATIBILITY.md) | 新增能力的三后端兼容矩阵与验证方法 |
| [`docs/ANIMATION.md`](docs/ANIMATION.md) | 关键帧/轨道、Player/Tree/状态机、glTF 蒙皮、根运动、ragdoll、编辑器与测试 |
| [`docs/PARTICLES.md`](docs/PARTICLES.md) | 3D 粒子模拟、local/world 坐标、碰撞、透明排序批处理、编辑器与测试 |
| [`docs/VISION.md`](docs/VISION.md) | **v8** MediaPipe 7 模型进程内推理引擎、macOS 摄像头采集、手势/表情双粒子特效与四后端验证 |
| [`docs/AUDIO.md`](docs/AUDIO.md) | **v8** Godot 风格音频子系统（多级拓扑总线 DAG、严格 Solo、17 种 DSP 特效、WAV/MP3/合成流、1D/2D/3D 多普勒声学、FFT 与音画同步 3D 粒子工作台） |
| [`docs/ASSET_PIPELINE.md`](docs/ASSET_PIPELINE.md) | **v8** Godot 风格运行时资产管线（`res://` 虚拟文件系统、`AnyFile`/`EngineImportable` 19 种导入资源类型、`.import` 侧车与 `.gdignore`、四后端 `Tex2DArray`/`Tex3D`、实时热重载与 FileSystem/Import 面板） |
| [`docs/VIDEO_SPRITE.md`](docs/VIDEO_SPRITE.md) | 媒体组件、音频总线、变时长图集、空间与遮挡、导入与打包 |
| [`docs/MEDIA_MAC_ACCEPTANCE.md`](docs/MEDIA_MAC_ACCEPTANCE.md) | macOS 编译、编辑与换源、显隐、打包回放和四后端验收步骤 |
| [`docs/MEDIA_PERFORMANCE.md`](docs/MEDIA_PERFORMANCE.md) | 渲染与解码性能分析、优化取舍、A/B 测量方法和局限 |
| [`docs/GAME_STUDIO.md`](docs/GAME_STUDIO.md) | Game Agent、多轮编辑与回退、离线模板、Game Center、打包和跨后端试玩 |
| [`docs/EDITOR.md`](docs/EDITOR.md) | **独立编辑器** Godot 4 风格 `genesis_editor` 架构设计、单源复用机制、组件动态编辑、六工作区与快捷键手册 |
| [`docs/PARTICLE_SCENE_REPLICATION.md`](docs/PARTICLE_SCENE_REPLICATION.md) | **独立编辑器** 1:1 复刻原版 `3d particles` 场景并导出 `.gpkg` 在 `GenesisDemo` 加载验收完整步骤 |
| [`docs/EDITOR_MAC_ACCEPTANCE.md`](docs/EDITOR_MAC_ACCEPTANCE.md) | **独立编辑器** macOS 四后端（Metal / OpenGL / Vulkan / WebGPU）编译、自测与人工交互验收指南 |
| [`docs/FOUR_APIS.md`](docs/FOUR_APIS.md) | Rendering / Compute / Ray Tracing / Encoder-Decoder 四大 API |
| [`docs/RAY_TRACING.md`](docs/RAY_TRACING.md) | 跨后端 GPU 光线追踪实现与扩展点 |
| [`docs/ENCODER_DECODER.md`](docs/ENCODER_DECODER.md) | 硬件编解码能力探测、软件回退与 API |
| [`docs/CASCADE_GAME.md`](docs/CASCADE_GAME.md) | Cascade 小游戏：包内容、玩法、物理、脚本与验证 |
| [`docs/REQUIREMENT_CHECKLIST.md`](docs/REQUIREMENT_CHECKLIST.md) | v4 / v5 全部子任务 → 实现 / 入口 / 测试 / 文档对照表 |
| [`docs/legacy/`](docs/legacy) | 历史文档（v1、v2.0 架构与 Piccolo 差距分析） |

## 目录

```
CMakeLists.txt / build.sh           构建（后端开关、依赖探测）
scripts/build_shaders.py            单源 GLSL → GLSL410 / SPIR-V / MSL
scripts/fetch_deps.sh               Linux 可选依赖（SDL2/Vulkan 头文件 + V8 + libav*）
scripts/fetch_lavapipe.sh           软件 Vulkan ICD（无驱动的容器）
scripts/fetch_shader_tools.sh       glslangValidator + spirv-cross
scripts/build_demo_packages.sh      重建示例 .gpkg 与 3DGS 样例
tools/genesis_pack.py               .gpkg 构建 / 校验 / 列表 / 解包
tools/gen_gsplat.py                 3DGS PLY 生成
assets/{models,textures,fonts,scripts}
assets/packages/                    cascade.gpkg / fx_showcase.gpkg + *_src 可编辑源
assets/splats/                      genesis_gaussians.ply
assets/media/                       sample.mp4（H.264 + AAC，离线生成）
src/genesis/rhi/{opengl,vulkan,metal,webgpu}
src/genesis/renderer                渲染系统、CommandBuffer、材质、RT、帧资源、管线缓存、Gaussian splat、shaders/
src/genesis/physics                 刚体、碰撞体、铰链、求解器
src/genesis/scene                   JSON scene 加载
src/genesis/resource                glTF/FBX/OBJ/图片 + asset_package(.gpkg)
src/genesis/reflection              RTTI 核心 + 引擎类型注册
src/genesis/script                  Lua VM、V8 JavaScript、沙箱、通用反射绑定
src/genesis/text                    SDF 字体
src/genesis/ui                      ImGui RHI 渲染器 + 反射 Inspector
src/genesis/api                      Rendering / Compute / RayTracing / EncoderDecoder API
src/genesis/animation                关键帧/Player/Tree/状态机、骨架蒙皮、ragdoll + 旧 sprite/compute
src/genesis/particles                固定步长 3D CPU 粒子模拟、配置序列化
src/genesis/vision                   MediaPipe 7模型 TFLite 进程内推理、Apple Vision 后端、macOS 摄像头与手势/表情粒子动效
src/genesis/audio                    Godot 风格 AudioServer、拓扑总线 DAG、17 种 DSP 特效、WAV/MP3/合成音频流、2D/3D 多普勒与音画同步系统
src/genesis/assets                   Godot 风格 AssetPipeline、19 种导入器、.gtex 多层纹理容器、依赖级联自动重导入与 22 场景覆盖审计
assets/vision/                       7 个官方 MediaPipe .tflite 模型 + testdata/ 真实测试图集
assets/audio/                        内置无缝循环 MP3 / WAV 音源资产与 default_bus_layout.json 默认混音台布局
src/genesis/{ecs,engine,platform_layer,foundation_layer}
demo/                               main.cpp · demo_app.{hpp,cpp} · demo_ui.cpp
editor/                             独立 Godot 4 风格 3D/2D/VFX 编辑器（core/ · bridge/ · ui/ · tests/）
tests/                              CPU + GPU(三后端) + 跨后端比对
docs/images/                        showcase 图、features/ 与 v4/ 功能截图
```

## 许可证

第三方依赖遵循各自许可证（imgui、Lua 5.4、cgltf、stb、VMA：MIT；SDL2、zlib：zlib）。引擎代码沿用仓库原有许可。

## 混合渲染与游戏资产

`hybrid_rt` 展示共享网格和 GBuffer 的阴影、GI、RTAO 与反射。Flappy Bird 和人机五子棋可从 `assets/packages` 中的游戏包动态启动。[架构](docs/HYBRID_RHI_ARCHITECTURE.md) · [macOS 五路径验收](docs/HYBRID_ACCEPTANCE.md) · [游戏包格式](docs/GAME_PACKAGES.md)
