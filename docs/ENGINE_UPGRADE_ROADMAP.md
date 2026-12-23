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
| P6-1 | [自动性能与画面回归](P61_REGRESSION.md) | 已验收 |

P0-2.1 补充了诊断依据。P0-3 在当帧路径上增加计时和回看。P0-3.1 统一 CPU 埋点与 GPU 采集，保留 Editor 和 Tracy 两个查看入口。P0-4 单独处理 Vulkan 能力协商，验收时用已有诊断和性能记录核对真实执行路径。

## 后续阶段

按已确认的优先顺序，P3-2 后优先推进 P5。每项启动时先核对已有实现，补齐缺口并验收，不重复建设。

- P5 AI Native 游戏制作：需求结构化、素材生成与装配校验、自动试玩与视觉修复、多轮增量编辑、模板与玩法复用。
- P4 游戏开发：粒子与特效编辑、动画状态机、导航与行为树、音频混音与空间音效、多人同步。
- P6 工程化：自动性能与画面回归、多平台 CI/CD、崩溃诊断、大场景压力和稳定性。
