# 引擎升级与验收顺序

每次只推进表中一项。完成实现、自动验证和可复现的验收说明后停下，等待用户人工 Review 和效果验收。用户确认通过并要求提交后再提交，按顺序进入下一项。未经验收的项目不标记完成。调整顺序须由用户明确确认。

| 顺序 | 工作项 | 进度 |
|---|---|---|
| P0-1 | Editor 统一编辑命令层与对象级 MCP | 已验收，`4a1041e` |
| P0-2 | RHI 能力矩阵和实际回退路径 | 已验收，`ac8e05f` |
| P0-2.1 | 设备探测与不支持原因分类 | 已验收，`1491f17` |
| P0-3 | [Pipeline 性能分析和慢帧捕获](EDITOR.md#pipeline-profiler) | 已验收，`e0d90fb` |
| P0-3.1 | [Editor Profiler 与 Tracy 统一采集](PROFILING.md#shared-frame-capture) | 已验收，`e0d90fb` |
| P0-4 | [Vulkan Ray Query 独立能力协商](HYBRID_RHI_ARCHITECTURE.md#vulkan-ray-query-独立协商)与[运行环境诊断](EDITOR.md#vulkan-运行环境) | 已验收，`ffabdb4` |
| P1-1 | [TileMap、Camera2D、Physics2D](WORLD_2D.md) | 已验收，`992b2ff` |
| P1-2 | [UI 布局、控件、Prefab](UI_AND_PREFAB.md) | 已验收，`03cddc9` |
| P1-3 | [TAA、阴影、Forward+](P13_RENDERING.md) | 已验收，`aa68a30` |
| P1-4 | [资源依赖闭包和内存预算](P14_RESOURCE_BUDGET.md) | 已验收，`d212a0f` |
| P1-5 | [GPU Driven、间接绘制和 GPU 剔除](P15_GPU_DRIVEN.md) | 已验收，`ee6435e` |
| P1-6 | [Mesh / Task Shader](P16_MESH_SHADER.md) | 已验收，`30bc742` |
| P1-7 | [异步计算与多队列](P17_ASYNC_COMPUTE.md) | 已验收，`3394173` |
| P1-8 | [VRS 和动态分辨率](P18_RESOLUTION.md) | 已验收，`b921c79` |
| P2-1 | [GPU 蒙皮、IK、动画 LOD](P21_MOTION.md) | 已验收，`6e75543` |
| P2-2 | [Jolt、地形流送和植被](P22_HIGHLAND.md) | 已验收，`1e645fe` |
| P2-3 | [DDGI、体积云雾](P23_SOLSTICE.md) | 已验收，`ce37a2a` |
| P2-4 | [虚拟纹理和资源流送](P24_ATLAS.md) | 已验收，`c9f9b63` |
| P2-5 | [GPU Ray Queue 和间接光追](P25_PRISM.md) | 已验收，`571e8b9` |
| P3-1 | [iOS / Android 原生交付](P31_MOBILE.md) | 已验收，`cb7572c` |
| P3-2 | [移动性能、热管理、功耗观测和内存回收](P32_MOBILE_PERFORMANCE.md) | 已验收，`23a0c2b` |
| P5-1 | [游戏需求拆解、设计审阅与玩法验收](GAME_STUDIO.md#结构化设计审阅) | 已验收，`23a0c2b` |
| P5-2 | [AI 素材生成与装配校验](GAME_STUDIO.md#素材装配验收) | 待人工验收，`23a0c2b` |
| P5-3 | [原生摄像头、表情与手势组件及 Game Agent 视觉输入验收](GAME_STUDIO.md#摄像头与视觉交互) | 已验收，Mac 上 My Game#9 真人撅嘴吹蜡烛通过，`23a0c2b` |
| P5-4 | [已有游戏的多轮增量编辑、跨轮回归与版本恢复](GAME_STUDIO.md#多轮增量编辑) | 已验收，待提交 |
| P5-5 | [模板库与可复用玩法模块](GAME_STUDIO.md#模板与参数) | 已验收，待提交 |
| P3-3 | [WebAssembly / WebGPU 网页游戏发布](P33_WEB.md) | 已验收，待提交 |
| P3-4 | [Android AAB 与 iOS IPA 签名发布](P34_RELEASE.md) | 本轮移动交付已验收（含《星穹穿梭》真机触控）；iOS 正式分发签名待匹配身份和描述文件实测 |
| P3-5 | [移动音视频、资源压缩与纹理适配](P35_MOBILE_MEDIA.md) | 待人工验收；已验证桌面四后端回放、iOS 模拟器画面及三种移动产物 |
| P5-2.1 | [双帧装配复核与修复](GAME_STUDIO.md#双帧装配复核与修复) | 待人工验收；真实多模态模型的识别与修订质量待实测 |
| P5-2.2 | [原生组件化生成](GAME_STUDIO.md#原生组件化生成) | 待人工验收，重点检查界面可编辑性、手工布局保护与旧工程兼容 |
| P4-1 | [粒子系统与可视化特效编辑器](P41_VFX.md) | 已验收 |
| P4-2 | [动画状态机与动画编辑器](P42_ANIMATION.md) | 已验收 |
| P4-3 | [导航与行为树](P43_NAV_BT.md) | 已验收 |
| P4-4 | [音频混音与空间音效](P44_AUDIO.md) | 已验收，`631faf9` |
| P4-5 | [多人同步与双人对战](P45_MULTIPLAYER.md) | 已验收，`9309bc5` |
| P6-1 | [自动性能与画面回归](P61_REGRESSION.md) | 已验收，`b697ac6` |

P0-2.1 补充了诊断依据。P0-3 在当帧路径上增加计时和回看。P0-3.1 统一 CPU 埋点与 GPU 采集，保留 Editor 和 Tracy 两个查看入口。P0-4 单独处理 Vulkan 能力协商，验收时用已有诊断和性能记录核对真实执行路径。

## 移动端画质、特效和轻量化

P6-1 之后先完成以下四个阶段，再回到 P6-2。每行单独开发和验收。保留同一套场景、组件、脚本和包格式。涉及画质和性能时，使用相同的输入复测，并分别标明桌面、浏览器和移动真机的结果。

| 顺序 | 工作项 | 进度 |
|---|---|---|
| M1-1 | [标准画质与性能基准场景](M11_REFERENCE.md)，Genesis、Three.js、Filament 共享输入 | 已提交，[首轮评测结论](M11_REFERENCE.md#首轮评测结论) |
| M1-2 | [高级 PBR 材质](M12_MATERIALS.md)，清漆、透射、折射率和各向异性 | 已验收 |
| M1-3 | [glTF 导入](M13_GLTF.md)，Morph Target、材质扩展、Draco、Meshopt | 已验收 |
| M1-4 | [材质节点编辑器与逐像素 Shader 表达式](M14_MATERIAL_GRAPH.md) | 已验收 |
| M1-5 | [色彩管理、LUT、抗锯齿、反射和景深](M15_CAMERA_EFFECTS.md) | 已验收 |
| M2-1 | [GPU 压缩纹理，KTX2、ASTC、ETC2、Basis Universal](M21_COMPRESSED_TEXTURES.md) | 已验收 |
| M2-2 | [移动渲染路径，控制带宽、全屏 Pass 和中间纹理开销](M22_MOBILE_POST.md) | 已验收 |
| M2-3 | [Shader 变体裁剪和预热](M23_SHADER_PIPELINES.md) | 已验收 |
| M2-4 | [设备能力与移动画质分级](M24_EFFECT_QUALITY.md) | 双端真机已复测，已验收。Redmi 压力场景自适应平均 9.67 提交帧/秒 |
| M2-5 | [模块裁剪、包体、内存和启动性能](M25_MOBILE_MODULES.md) | 已验收。iPhone 14 真机和两端模拟器已测，Redmi 安装被系统取消 |
| M3-1 | [GPU 粒子模拟](M31_GPU_PARTICLES.md) | 已验收，`62c917b` |
| M3-2 | [网格粒子和软粒子](M32_PARTICLE_SURFACES.md) | 已验收，`7908ff6` |
| M3-3 | [扭曲、溶解、菲涅耳效果和深度淡化](M33_SURFACE_FX.md) | 已验收，`d18ad4d` |
| M3-4 | [特效材质与可视化 VFX 编辑](M34_SURFACE_LAYERS.md) | 已验收，`09a1857` |
| M3-5 | [透明物体过度绘制分析与优化](M35_TRANSPARENT_OVERDRAW.md) | 已实现，待人工验收 |
| 核心稳定性 | [场景层级、实体句柄、脚本清理、UBO 布局与 Android 恢复尺寸](ENGINE_REVIEW_2026-12-28.md#核心稳定性修复与验收) | 已验收，桌面、Web 和 [Redmi 真机复测](ENGINE_REVIEW_2026-12-28.md#android-真机复测)通过 |
| M4-1 | [Android AAR](M41_ANDROID_AAR.md) 与 iOS XCFramework | Android 1.0.1 已通过宿主重复进入与退出验收。iPhone 已完成独立 Player 真机测试，XCFramework 和 iOS 宿主集成待开发 |
| M4-2 | 宿主 Surface、UIView、透明背景和离屏输出 | 待 M4-1 双端 SDK 验收 |
| M4-3 | 生命周期、资源释放、多实例和资源共享 | 待 M4-2 验收 |
| M4-4 | 运行时加载与宿主交互 API | 待 M4-3 验收 |
| M4-5 | 多档真机性能与稳定性验证 | 待 M4-4 验收 |

## 3DGS 与离线渲染

根据[分支评审](REVIEW_3DGS_GPU_STUDIO_RENDERER.md)分项移植。每项独立验收，保留当前引擎已有的 glTF、动画和阴影实现。

| 顺序 | 工作项 | 进度 |
|---|---|---|
| GS-1 | [桌面 3DGS 加载、CPU 参考、GPU 投影排序与实例绘制](GAUSSIAN_SPLATTING.md) | 已通过人工验收 |
| GS-2 | [ECS 组件、独立图节点、Editor 导入与撤销、热更新和 GPKG 独立交付](GAUSSIAN_SPLATTING.md#gs-2-场景和编辑器验收) | 已通过人工验收 |
| GS-3 | [可见性压紧、间接绘制、设备预算及真实扫描场景性能](GAUSSIAN_SPLATTING.md#gs-3-可见性与性能验收) | 桌面四后端与实扫验证通过，已通过人工验收 |
| GS-3 移动端优化 | [SPZ 分层导出与运行时距离 LOD](GAUSSIAN_SPLATTING.md#移动端分层-lod)、[大点裁剪](GAUSSIAN_SPLATTING.md#移动端大点裁剪) | 双端真机已复测，已通过人工验收。Redmi 原生 10 万点在 1.8σ 下由 18.47 提升至 30.74 FPS，iPhone 建议保留默认画质 |
| GS-4 | GLB 无窗口离线工具、棚拍预设与按时长重采样 | 待启动 |

## 原路线与后续阶段

按已确认的优先顺序，P3-2 后优先推进 P5。每项启动时先核对已有实现，补齐缺口并验收，不重复建设。

- P5 AI Native 游戏制作：需求结构化、素材生成与装配校验、自动试玩与视觉修复、多轮增量编辑、模板与玩法复用。
- P4 游戏开发：粒子与特效编辑、动画状态机、导航与行为树、音频混音与空间音效、多人同步。
- P6 工程化：自动性能与画面回归、多平台 CI/CD、崩溃诊断、大场景压力和稳定性。
