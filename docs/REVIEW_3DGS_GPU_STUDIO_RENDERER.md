# 3DGS GPU 渲染与 GLB 离线工具分支评审

**建议保留 3DGS 的算法和资源接入设计，暂缓整支合并。** 桌面 Metal 和 Vulkan 已有可复现的画质与性能收益。默认构建会静默导出白图，点云分组会破坏遮挡，编辑器可视化管线会漏画。建议先在当前引擎上移植一个可独立验收的 3DGS 功能，再单独处理 GLB 离线工具。

## 比较范围

评审对象为 [feat/3dgs-gpu-studio-renderer 的 7f81a0c](https://github.com/502559799/Genesis-Render/commit/7f81a0cadbd854204bb1ffc3d404645737903cd8)。共同祖先是 `2016b15`。目标分支独有 1 个提交，改动 52 个文件，新增 6,280 行、删除 241 行。当前 `feature/ai-game-studio` 的 `a394d72` 在共同祖先之后另有 43 个提交。以下行号指向被评审提交，现有引擎能力另行标明。

在隔离副本执行 `git merge-tree --write-tree --name-only a394d72 7f81a0c`，有 **20 个文件存在内容冲突**，涉及渲染帧、管线缓存、动画、Vulkan、Editor、打包和构建。模拟合并只包含已提交版本，当前工作区的稳定性和移动端改动也与分支重叠了 7 个文件。GitNexus 识别到 33 条相关执行流程，下面的判断以源码和实际运行结果为准。

## 改动与取舍

| 领域 | 分支增加的能力 | 接入当前引擎的建议 |
|---|---|---|
| 点云格式与画质 | 标准 ASCII、大小端二进制 PLY，SuperSplat 压缩 PLY，32 字节 `.splat`，SPZ v1–v3。用三维协方差投影出屏幕椭圆，支持 0–3 阶球谐、局部坐标视线、预乘透明混合和场景深度测试 | 保留加载器、CPU 参考实现与解析着色器。SPZ v4 明确不支持。现有圆形贴图路径仍可作为兼容选项 |
| GPU 计算 | 投影及剔除、直方图、前缀和、散射、四边形展开共 5 个计算着色器。6 轮 4 位基数排序使用 24 位深度键。静态数据按版本缓存，临时缓冲按在途帧分配 | 桌面方案可行。接入现有 RHI 能力查询、显存预算、性能统计和降级记录，避免单靠设备名判定 |
| 编辑器与资源 | 增加 GaussianSplat 组件、场景读写、反射、检查器、拖放、热更新、静态校验和 GPKG 资源收集。Demo 改用新提交接口 | 复用当前编辑器的撤销、依赖收集及打包流程。现有 [GaussianSplats 图节点](../src/genesis/renderer/render_system_frame.cpp) 还调用旧的 `record()`，应统一到公共渲染入口 |
| 离线渲染 | Metal、Vulkan、WebGPU 无窗口初始化，Vulkan 延迟创建命令缓冲。两个命令行程序可写 PNG 和原始 RGB，两个 Python 脚本负责视频编码 | 独立移植无窗口模式和导出工具，回归已有截图、自动试玩、移动端生命周期。点云序列逐文件播放，未实现时间维度上的高斯插值 |
| GLB 与光照 | POSITION / NORMAL 形变、权重轨道、CPU 形变后蒙皮、纯色 IBL、自动取景、双方向光、5×5 PCF、精确 sRGB 输出、超采样 | 保留离线预设。当前引擎已有 [M1-3 形变与压缩模型](M13_GLTF.md)、GPU 蒙皮和级联阴影，继续使用现有实现。没有相同相机、光源和材质下的 Blender 参考图，不能据此认定画面等价 |

## 影响合入的发现

### P0　默认构建可输出全白图片并返回成功

提交说明明确省略了生成产物。默认 AUTO 在本机沿用 27 个旧着色器，缺少 5 个计算着色器和 2 个绘制着色器。Metal 从计算回退到 CPU 后，仍缺少共用的顶点、片元着色器。[绘制代码](https://github.com/502559799/Genesis-Render/blob/7f81a0cadbd854204bb1ffc3d404645737903cd8/src/genesis/renderer/render_system_frame.cpp#L1023-L1035) 在管线创建失败后跳过绘制，CLI 抓到背景即返回 0。实测 512×512 图片所有 RGB 通道均为 255。默认 WebGPU 专项测试也因缺少新着色器而失败。

默认 CTest 3/3 通过。[CMake](https://github.com/502559799/Genesis-Render/blob/7f81a0cadbd854204bb1ffc3d404645737903cd8/CMakeLists.txt#L844) 使用 `--no-window` 排除了 GPU 测试，[专项用例](https://github.com/502559799/Genesis-Render/blob/7f81a0cadbd854204bb1ffc3d404645737903cd8/tests/test_new_features.cpp#L1124-L1127) 在计算不可用时直接返回。建议按当前分支的着色器生成规则提交完整变体，校验注册表及载荷。强制 GPU 验收应断言实际路径，自动回退应记录原因，绘制失败应传递到 CLI 退出码。

### P1　分组破坏跨点云的透明排序

[分组逻辑](https://github.com/502559799/Genesis-Render/blob/7f81a0cadbd854204bb1ffc3d404645737903cd8/src/genesis/renderer/render_system_frame.cpp#L929-L955) 按深度测试、透明度阈值和透明度上限分组，只对每组内部做深度排序。用两个同心点，前红后蓝，透明度均为 0.98，先提交红点，再提交蓝点。

| 试验 | CPU 和 Metal GPU 的中心 RGB |
|---|---|
| 两点阈值同为 1/255 | (250, 0, 5)，近处红点正确遮挡 |
| 只把远处蓝点的阈值改为 0.005 | (5, 0, 250)，远处蓝点覆盖红点 |
| 保持不同阈值，反转提交顺序 | (250, 0, 5)，结果随提交顺序变化 |

建议将阈值和上限作为每点或每实例参数，在相同深度策略下统一排序。不同深度策略显式分层。透明网格与点云目前也是先后绘制，应补充玻璃、粒子和点云交错的遮挡用例。

### P1　编辑器可视化管线漏画，统计保留上一帧

Forward 与 FrameGraph 都调用了 `prepareGaussianClouds` 和 `drawGaussianClouds`。[PipelineGraph 的 ScenePass](https://github.com/502559799/Genesis-Render/blob/7f81a0cadbd854204bb1ffc3d404645737903cd8/src/genesis/renderer/render_system_frame.cpp#L2478-L2490) 跳过这两步。实测切到 Cinematic PBR 预设并仅提交近处红点后，中心 RGB 变为 (0, 0, 0)，绘制统计仍显示上一帧的 2 个点。建议三条路径共用场景绘制逻辑，在帧开始时重置统计，并验证图节点和 ECS 同时存在时不会重复绘制。

### P1　GLB 形变与已验收功能重叠，静态权重和时间采样有偏差

- 模拟合并中 `gltf_importer.cpp` 没有文本冲突，但会保留两段目标写入和两套权重导入逻辑。当前 [ModelData::needsPose()](../src/genesis/resource/resource_types.hpp) 已考虑纯静态形变。分支的 [spawnModel](https://github.com/502559799/Genesis-Render/blob/7f81a0cadbd854204bb1ffc3d404645737903cd8/src/genesis/engine/engine.cpp#L592-L596) 只检查蒙皮或动画。用 Iris 移除动画，将节点权重分别设为 [0,0] 和 [1,0]，两张 PNG 逐字节相同。
- [权重采样](https://github.com/502559799/Genesis-Render/blob/7f81a0cadbd854204bb1ffc3d404645737903cd8/src/genesis/animation/animation.cpp#L390-L399) 将 glTF STEP 当作最近邻，区间中点就跳到下一个值。STEP 应保持当前值直到下一关键帧。
- [GLB 工具](https://github.com/502559799/Genesis-Render/blob/7f81a0cadbd854204bb1ffc3d404645737903cd8/tools/genesis_render_glb.cpp#L166-L183) 取第一段动画的最大关键帧数作为输出帧数。`--fps` 仅覆盖播放速率。Iris 的 Bloom 有 4 个关键帧，时长 6 秒，实测 24 fps 下仅输出 4 帧，播放约 0.17 秒。建议增加按原时长重采样模式，6 秒按 24 fps 输出 144 帧，并独立提供变速选项。

### P1　大点云的带宽、显存和统计需要优化

[临时缓冲分配](https://github.com/502559799/Genesis-Render/blob/7f81a0cadbd854204bb1ffc3d404645737903cd8/src/genesis/renderer/gaussian_splat_gpu.cpp#L475-L507) 每点每帧槽约 208 字节，其中投影占 48、双缓冲键值占 16、4 个展开顶点占 144。百万点双帧槽加静态输入约 **480 MB**，启用三阶球谐约 **660 MB**。这是按十进制字节推算的主要 GPU 缓冲，未计 CPU 副本、扩容、其他资源和运行时开销。单个顶点缓冲就有 144 MB，需要核对设备的单次存储绑定上限。

剔除只写哨兵，后续继续全量排序、写退化四边形并提交。[统计](https://github.com/502559799/Genesis-Render/blob/7f81a0cadbd854204bb1ffc3d404645737903cd8/src/genesis/renderer/gaussian_splat_gpu.cpp#L816-L824) 把输入数同时记为总数、可见数和绘制数。实测 100 万点中只有 10 万在视野内，GPU 仍报告 100 万可见。建议先压紧可见索引，再用共享四边形、实例化顶点读取和间接绘制，优先消除 144 字节的逐点展开。给缓存设置预算并限制分配，上传失败时应明确降级或报错，避免部分点云被跳过。

## 画面与性能实测

Apple M4 Max、macOS、Release，隔离副本内重新生成了 34 份 GLSL、SPIR-V 和 MSL，未改生产分支着色器。Metal 和 Vulkan（MoltenVK）各通过 10 个 Gaussian 测试、132 项断言，包含实际 GPU 路径、旋转球谐、2 万点排序和 FrameGraph。OpenGL 4.1 通过 10 个测试、101 项断言，使用 CPU 投影和排序。机器缺少 naga，重新生成时未生成 WGSL，WebGPU 无法完成验证。Android、iOS、浏览器、原生 OpenGL 4.3 Compute 尚无实测结论。

**样例本身有一处旧问题。** [生成器](https://github.com/502559799/Genesis-Render/blob/7f81a0cadbd854204bb1ffc3d404645737903cd8/tools/gen_gsplat.py#L54-L56) 写入线性尺度，标准 3DGS PLY 加载器按对数尺度解码。原始 12,000 点样例在新 CLI 中呈大片紫色。仅将临时 PLY 的三个尺度改为对数后，双螺旋恢复。此时 Metal 和 Vulkan 的结果与 Metal CPU 参考图相比，8 位 RGB 平均绝对误差均约 0.00015，最大差 1。该结果验证实现间的一致性，尚缺独立 gsplat 参考图和真实扫描场景的画质比较。

**性能试验** 使用固定随机种子、静态三轴不同尺度的小高斯点、零阶球谐、512×512、深度测试及排序开启。每组预热 4 帧，取随后 11 帧的中位数，独立执行两轮。下表是两次中位数的范围，计时从点云提交到同步回读，包含渲染与回读，排除文件解码和首次上传。

| 点数与可见比例 | CPU 投影、排序 + Metal 绘制 | Metal GPU 计算 + 绘制 |
|---|---:|---:|
| 1.2 万，100% | 0.82–1.04 ms | 0.65–0.98 ms |
| 10 万，100% | 2.61–2.98 ms | 0.79–0.80 ms |
| 100 万，100% | 34.25–36.78 ms | 3.94–3.99 ms |
| 100 万，10% | 3.91–4.15 ms | 2.38–2.41 ms |

百万点全可见时加速约 8.6–9.3 倍。小规模或大量离屏时收益缩小，真实场景还受投影面积、重叠和球谐阶数影响。建议在可见性压紧和实例化完成后再测分块排序的收益。

## 建议的移植顺序与验收条件

1. **先移植桌面 3DGS 核心。** 以当前分支为基线，引入格式加载、CPU 参考路径、GPU 计算、绘制和完整着色器产物。干净检出应可运行。加入强制 GPU、实际回退、跨阈值遮挡、正交相机和图像回归。当前两条投影路径都按透视 FOV 计算，正交视图需要独立处理。
2. **再打通编辑器和交付。** 统一 Forward、FrameGraph、PipelineGraph、现有图节点和 ECS。验证拖放、修改与撤销、保存重开、热重载，以及移除源文件后独立运行 GPKG。
3. **按设备预算优化。** 先做可见性压紧、实例化及真实统计，再用真实扫描的三阶球谐模型测 1080p、移动相机、首帧、P95 帧耗时和内存峰值。序列工具目前一次加载全部帧，长序列应改为有限预读与滚动释放。桌面验证后再评估移动端和 WebGPU 的默认策略。
4. **独立移植 GLB 离线工具。** 沿用已验收的 glTF、动画和阴影系统，只增加无窗口运行、棚拍预设和可控重采样。通过静态 Morph、STEP、带蒙皮的形变、Draco、Meshopt 和 Blender 同条件参考图后再声明支持范围。
