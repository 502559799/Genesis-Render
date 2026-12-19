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
| P3-1 | [iOS / Android 原生交付](P31_MOBILE.md) | 已验收 |

P0-2.1 补充了诊断依据。P0-3 在当帧路径上增加计时和回看。P0-3.1 统一 CPU 埋点与 GPU 采集，保留 Editor 和 Tracy 两个查看入口。P0-4 单独处理 Vulkan 能力协商，验收时用已有诊断和性能记录核对真实执行路径。
