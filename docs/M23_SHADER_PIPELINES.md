# M2-3 Shader 变体裁剪和图形管线预热

**构建时默认裁剪未启用后端的 Shader 数据。场景预热默认关闭。** 在有加载画面的关卡中，如果首帧创建图形管线的 CPU 耗时明显，可以启用预热。它将这部分工作前移到加载阶段，仍需要实际编译。是否缩短从启动到可交互的时间，需要单独测量。

## Editor 人工验收

在仓库根目录执行以下命令。

```sh
cmake --build build --target GenesisPlayer GenesisEditor GenesisTests -j 8
./build/bin/genesis_editor --assets assets --backend metal --workspace pipeline --scene assets/scenes/camera_lab.scene.json
```

1. 展开 **Pipeline → Shader pipelines**。原场景的 **Prewarm on scene load** 应为关闭。**Build** 显示当前 Editor 内嵌的 Shader 数、语言变体数和数据大小。四后端构建有 49 个 Shader、196 份变体，约 3.02 MiB。
2. 点击 **Warm now**。这次操作只在当前进程准备管线，不改场景设置。场景已经显示时，很多管线已在缓存中。保持设置不变再次点击，期望 **Last warmup** 为 0 new、若干 cached、0 failed。这里的 cached 按去重后的预热请求计数。
3. 勾选 **Prewarm on scene load**，另存场景，退出 Editor 后用新进程打开副本。可先导出 `.gpkg` 再载入，开关应保留。**Last warmup** 显示上次预热的 CPU 总耗时，包含遍历和创建。**First frame** 记录加载后第一帧，**Last frame** 记录最近一帧，二者显示的毫秒数仅统计缓存未命中时的创建耗时。hits 为成功复用次数。同一管线可在一帧复用多次。
4. 在 **Game** 检查圆环、反射、景深与调色。切换 **Thumbnails** 或 **Fuse output** 后仍应正常显示。改变输出格式或路径可能触发额外创建，稳定后应回到 0 new。**Warm now** 不会改写 **First frame**。默认缩略图、Editor 界面和检查器会额外使用管线，本机 Editor 带缩略图时预热 13 条后首帧又创建 4 条。独立 Player 不绘制这些界面。

## 变体保留规则

[生成脚本](../scripts/build_shaders.py) 为每种语言的数据和注册表项生成编译守卫。[构建选项](../cmake/GenesisShaders.cmake) 只影响注册表编译单元。各平台可共用同一份已生成源码，不需要在切换平台时重新烘焙，也不改动项目素材或包格式。

| 启用的后端 | 保留的数据 | 作用 |
|---|---|---|
| OpenGL | GLSL | 运行时编译 |
| Vulkan | SPIR-V | 图形和计算阶段 |
| Metal | MSL | 创建着色器库和函数 |
| WebGPU | WGSL 和 SPIR-V | 浏览器和 Dawn 使用 WGSL，原生转换与资源反射仍读取 SPIR-V |

多个后端取并集。被裁剪字段为 `nullptr` 和 0。所有 Shader 名称、材质分支和已启用后端的动态能力都保留。需要完整语言表时配置 `-DGENESIS_STRIP_UNUSED_SHADER_VARIANTS=OFF`。该选项只能保留生成文件中已有的内容。主动启用 `GENESIS_REBUILD_SHADERS=ON` 且启用 WebGPU 时，生成器需要可用的 naga 和宿主 C++ 编译器。

### 实测体积

同一台 Apple M4 Max，Release，本项开始前的本机构建与本项最终构建对比。Android 使用相同 NDK r27d 的 `llvm-strip --strip-unneeded`。以下均为未压缩文件字节数，包含新代码和统计开销。应用商店下载大小、APK 压缩率和游戏包大小需另测。

| 目标文件 | 改动前 | 改动后 | 变化 |
|---|---:|---:|---:|
| Android arm64 Vulkan，libmain.so | 16,823,096 | 14,520,464 | −2.20 MiB，−13.69% |
| iOS arm64 Metal，GenesisMobile | 19,964,104 | 17,287,208 | −2.55 MiB，−13.41% |
| WebGPU，genesis_web_player.wasm | 14,454,026 | 12,958,834 | −1.43 MiB，−10.34% |
| 桌面四后端，genesis_player | 19,708,064 | 19,730,544 | +22,480 字节，+0.11% |

## 预热范围

[M3-2](M32_PARTICLE_SURFACES.md) 为启用粒子图层的场景增加了粒子图形管线预热。它根据设备能力和发射器配置选择 CPU 或 GPU 绘制变体。场景有软粒子时，硬粒子也可能排到采样深度的通道内，因此会同时准备这两种绘制方式。粒子模拟的计算管线仍按需创建。

- [场景加载器](../src/genesis/scene/scene_loader.cpp) 只在完整场景成功加载后读取预热请求。设置为 `render.prewarm_pipelines = true` 时生效。旧场景省略字段即关闭，保存关闭状态时也省略字段。Prefab 实例化不会单独预热。
- [预热逻辑](../src/genesis/renderer/pipeline_warmup.cpp) 从环境组件、可见网格和材质覆盖、实例化条件、UI、媒体、Forward、FrameGraph 及可视化图的活跃节点推导候选。不调用脚本、不推进模拟、不提交额外帧，也不提前执行 IBL 烘焙。自定义 CommandBuffer、运行时新增材质、设备相关回退和部分特殊路径仍按需创建。
- 复用 [PipelineCache](../src/genesis/renderer/pipeline_cache.cpp)。无深度附件时关闭深度测试，禁用深度测试时统一无效的写入与比较状态。附件格式、资源布局、顶点布局、混合、剔除等有效差异仍分开缓存。WebGPU 在 Shader 省略绑定时只复用同名布局内的纹理类型，避免 IBL 的立方体纹理影响后处理历史纹理。
- 每次同步预热最多处理 **32 个不同的图形管线键**，含已缓存项。达到上限后其余管线仍可按需创建。预热失败不会写入失败缓存，正式绘制可重试。一次 36 种材质状态的压力测试中，各后端都触发上限，首帧补齐，第二帧没有新增或失败。此次准备 32 条管线耗时约 358 至 618 毫秒。数量限制无法保证耗时上限。
- 统计只覆盖经过该缓存的图形管线，不含独立计算管线、外部光追实现或驱动内部延迟编译。缓存随渲染器生命周期复用。重开场景不会清空缓存，重新启动进程后驱动也可能存在磁盘缓存。

## 自动复测

```sh
python3.14 tests/test_shader_generation.py
python3.14 tools/test_mobile_profile.py
./build/bin/genesis_tests --all-backends --filter m23
python3.14 -B tools/compare_shaders.py --all-backends --out build/shader-comparison
python3.14 -B tools/compare_shaders.py --emit-mobile --out build/shader-mobile
```

[对照工具](../tools/compare_shaders.py) 依赖 NumPy 和 Pillow，支持以 `--backend metal` 替换 `--all-backends`。每组使用独立 Player 进程、同一场景和固定时间步。记录启动帧，随后连续采样 10 帧，再截取同一时刻的画面。工具核对实际后处理路径、首帧新增数、后续创建和失败数、绘制次数、三角形、非黑屏及 RGB 最大绝对差。输出目录包含成对场景、逐帧 JSON、截图、差异图和 `report.json`。GPU 单测另行检查首帧读回、重复请求、开关存档、运行中切换路径和上限回退。

下表为本机单次采样。**首帧新增** 指关闭和开启预热的两次运行，**加载预热** 只列开启时的额外同步工作。双效果链使用 AO、Bloom 和 HDR Composite，Camera Lab 使用反射、景深、合成、LUT 和 FXAA。桌面为 1280 × 720。两组四后端均为零失败，后续 10 帧均无新增，同一后端的成对截图 RGB 最大差为 0。

| 后端 | 双效果首帧新增 | 加载预热 | Camera Lab 首帧新增 | 加载预热 |
|---|---:|---:|---:|---:|
| OpenGL | 12 → 0 | 61.42 ms | 13 → 0 | 63.66 ms |
| Vulkan | 12 → 0 | 19.10 ms | 13 → 0 | 21.57 ms |
| Metal | 12 → 0 | 1.24 ms | 13 → 0 | 1.22 ms |
| WebGPU 桌面 | 12 → 0 | 9.30 ms | 13 → 0 | 8.66 ms |
| Chrome WebGPU，960 × 540 | 12 → 0 | 93.40 ms | 13 → 0 | 101.40 ms |

另用本项开始前和本项最终版的 Player 对比原有 Camera Lab 路径，均关闭预热。固定 1280 × 720，稳定 30 帧后采样 90 帧，四后端均为 18 次绘制和 31,200 个三角形，截图逐像素相同。渲染 CPU 中位数按旧版到新版分别为 OpenGL 1.221 → 1.189 ms、Vulkan 0.023 → 0.023 ms、Metal 0.065 → 0.061 ms、WebGPU 0.120 → 0.108 ms。单轮结果未观察到明显稳态回退，不能据此推断帧率提升。

### 移动复测

`--emit-mobile` 生成 `composite-lazy.gpkg`、`composite-warm.gpkg`、`fxaa-lazy.gpkg` 和 `fxaa-warm.gpkg`。使用 [移动端性能采集](P32_MOBILE_PERFORMANCE.md) 的 `export-mobile --profile` 生成诊断包。每次启动单独收集日志，检查 `Genesis startup` 或报告中的 `summary.startup`。

- `prewarm`、`warm_ms`、`warm_created`、`warm_hits`、`warm_failed`、`warm_limited` 对应预热请求、总耗时、创建、命中、失败及是否超出数量上限。
- `first_ready=1` 时读取 `first_created`、`first_failed`、`first_create_ms`。评估整个启动过程还要看 `boot_ms` 和首次可交互时间，不能只看首帧管线数。
- Chrome WebGPU 已实际运行四个包，成对截图逐像素一致。iOS 模拟器 Metal 实际加载 Camera Lab 的两个包，2556 × 1179，首帧新增 13 → 0，均无失败，截图逐像素一致。两次启动共享系统缓存，启动时间不作速度比较。
- Android arm64 和 iOS arm64 均完成 Release 与诊断构建并校验内置包。Android 调试 APK 验签通过，iOS 真机产物未签名。本项尚无 Android 或 iOS 实机帧率、启动耗时及功耗数据。

## 本轮回归记录

四后端合计 841 项，819 通过、22 跳过、0 失败，跨后端画面对照通过。跳过项包括 18 次其他后端不适用的 WebGPU 专项、3 次设备不支持原生内联查询，以及 1 次上下文没有计算着色器 API。日志中的 94 条错误来自损坏文件、缺失资源和无效脚本或场景等负向用例。M2-3 单独运行 14 项，457 个检查，零失败、零跳过、零错误日志。Editor 核心及打包测试 886 个检查通过，另通过材质图和管线图 UI 测试、4 项 Shader 生成与裁剪测试、10 项移动采集测试。
