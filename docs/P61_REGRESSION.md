# P6-1 自动性能与画面回归

修改渲染器、场景或游戏逻辑之前，先记录一份已认可的画面和性能数据。修改后用同一套参数重跑，检查哪里变了、慢了多少。需要定位单帧开销时，可以继续用 [Pipeline Profiler](EDITOR.md#pipeline-profiler) 或 [Tracy](PROFILING.md#shared-frame-capture)。

## 在 Editor 里验收

从仓库根目录运行。需要桌面 Editor、Player，以及安装了 NumPy 和 Pillow 的 Python 3。Editor 默认使用构建时选定的 Python，也可用环境变量 `GENESIS_STUDIO_PYTHON` 指定解释器的绝对路径。

```sh
cmake --build build --target GenesisEditor GenesisPlayer -j 8
./build/bin/genesis_editor --assets assets --backend metal --workspace regression
```

1. 在 **Pipeline → Regression** 选择 **Relay Arena**。点击 **Record baseline**，看到绿色 `recorded` 和球场画面。已有基线时直接点 **Compare**。
2. 不改场景再点 **Compare**。通过时显示绿色 `passed`。左图是基线，中图是本次截图，右图是差异热力图。全黑表示两张图的 RGB 完全相同，越亮表示该处颜色偏差越大。点图放大，再点还原。
3. 要验证自己的修改，先将场景另存为副本，选择 **Saved scene** 并录制基线。修改一块大面积可见材质的颜色，保存到原副本路径再比较。预期显示红色 `failed` 和变色区域。还原颜色并保存，再比较应恢复。未保存的改动不会进入采集。**Relay Arena** 选项始终读取内置样例文件。
4. 勾选 **All 4 backends** 后使用单独的基线目录。先录制再比较，点击后端名切换报告。在非 GL 后端勾选 **Compare images to GL**，左图切换为本轮 OpenGL 画面。下方性能表始终比较该后端与自己的历史基线。
5. 展开 **Pass criteria** 查看判定标准。**?** 提供操作说明，**Cancel** 中止采集，**Reload** 从磁盘重读报告，**Copy report path** 复制 `latest.json` 的路径。确认画面更改符合预期后，才用 **Replace baseline... → Replace** 更新基线。失败的录制不会替换已有基线。

选择 **PBR Reference** 可用同样的步骤复测标准头盔的高光、磨损纹理和环境光。它读取内置的 [PBR 场景](../assets/scenes/pbr_reference.scene.json)，不切换当前编辑的场景。若要比较 Genesis、Three.js 和 Filament 的画面，按[标准画质与性能基准](M11_REFERENCE.md)运行命令行工具。Editor 的 **Compare** 只复测原生 Player。

## 命令行与报告

Editor 和命令行共用 [genesis_regression.py](../tools/genesis_regression.py)。以下示例需要本机四个图形后端均可用。只测一个后端时，将两条命令中的 `--all-backends` 都换为 `--backend metal`，并使用另一个输出目录。

```sh
python3 tools/genesis_regression.py record assets/scenes/relay_arena.scene.json --out /tmp/p61-demo --all-backends
python3 tools/genesis_regression.py compare assets/scenes/relay_arena.scene.json --out /tmp/p61-demo --all-backends
./build/bin/genesis_editor --regression-dir /tmp/p61-demo
```

- 输入可以是独立的 `.scene.json`、`.gpkg`、项目目录或 `genesis.project.json`。只有独立场景可用 `--assets` 指定资源根目录。测试引擎变更时可用 `--player` 指定待测的 Player 二进制。
- 默认参数为 `--width 960 --height 540 --warmup 30 --samples 90 --seed 42`。支持宽 64 到 4096、高 64 到 2160、预热 0 到 600 帧、采样 5 到 600 帧。四后端按 `gl`、`vulkan`、`metal`、`webgpu` 顺序串行执行。各后端超时 120 秒。设备缺失或后端意外回退会报错。
- 每个项目、设备、测试配置使用独立的 `--out`。工具检查目标文件名、平台、架构、后端列表、尺寸、种子和帧数。不同目录的同名目标仍需人工区分。Editor 默认写入 `build/regression/<场景文件名和路径散列>/<后端名或all>/`。
- `baseline.json` 指向上次成功录制的基线，`latest.json` 指向最近一次完成采集的报告。每次在新的 `run-*/` 下保留 `report.json`、各后端的 `.frames.json` 逐帧数据、PNG、历史差异图 `.diff.png` 和相对本轮 GL 的差异图 `.parity.png`。分享时保留整个报告目录。旧目录不会自动清理，清理时请保留两份索引引用的采集目录。
- 命令行只有 `record --replace` 可以覆盖已有基线。退出码 0 表示录制成功或复测通过，1 表示发现退化或空白画面，2 表示参数、基线或采集错误。参数或配置不匹配时直接查看终端错误，磁盘上可能仍是前一次报告。

## 如何判断退化

| 指标 | 默认触发条件 |
|---|---|
| 整帧、CPU 更新、CPU 渲染、GPU 的 P50 | 耗时增加超过 25% 且超过 0.6 ms |
| 整帧、GPU 的 P95 | 耗时增加超过 35% 且超过 2 ms |
| 峰值 RSS、CPU 资产缓存、GPU 纹理缓存 | 占用增加超过 15% 且超过 4 MiB |
| 画面 | RGB 平均绝对误差大于 1.5/255，或任一通道偏差大于 8 的像素占比超过 2%，或亮度 SSIM 低于 0.985 |
| 渲染条件 | 实际渲染路径、动态分辨率开关或采样期间的场景尺寸集合变化 |

P50 是中位数。P95 表示约 95% 的采样帧耗时在这个数值以内，适合观察慢帧。性能指标同时超过百分比和绝对值才标红，以减少低耗时场景中的误报。SSIM 使用 8×8 亮度分块，边缘复制补齐，越接近 1 表示结构越相似。最大通道误差只供诊断。近乎纯色或黑屏会直接失败。四后端模式的跨后端画面对比沿用同一组画面阈值，录制时也执行。

阈值可以通过 `--limits limits.json` 部分覆盖。下列 JSON 展示全部默认值。实际使用的阈值保存在每次报告中。

```json
{
  "time_pct": 25, "time_ms": 0.6, "tail_pct": 35, "tail_ms": 2,
  "memory_pct": 15, "memory_mib": 4,
  "mae": 1.5, "min_ssim": 0.985, "pixel_delta": 8, "changed_pct": 2
}
```

## 采集口径与边界

- 每个后端启动独立的离线、无窗口 Player，使用临时存档。Playtest IPC 先启动 1 帧，向支持 `setSeed` 的游戏探针传入种子，然后以 1/60 秒步长预热和采样。默认在第 121 帧读取最终合成画面。截图读回和 PNG 编码在计时结束后进行。
- `profile` 复用引擎的 `Profile::Capture`、`Profile::Frame` 和 RHI 时间戳。仅在采样批次首尾等待 GPU，逐帧保留异步结果。普通游戏运行不会自动启动回归采集。**Headless FPS** 是含末尾 GPU 排空的批次吞吐量，不能用来预测显示器上的帧率。它与绘制次数、三角形数都只作诊断。
- GPU 时间的覆盖范围随后端而异。报告展示时间来源和有效帧数。有效样本低于 80% 或多种来源混合时显示 `N/A`。若基线有有效 GPU 计时而本轮丢失，则判定失败。设备名或有效计时来源变化时拒绝比较。测量时尽量保持相同的机器负载、温度和电源状态，临界值附近建议复测。
- 峰值 RSS 取 macOS 或 Linux 上 Player 进程从启动到采样结束的驻留内存峰值。CPU 资产统计结束时的模型与贴图缓存，GPU 纹理统计采样期间场景纹理缓存的最大值。这些指标可能重叠，不能相加推算总显存。
- 本轮检查固定时点的单张画面。需要输入才开始的游戏会停留在标题或待机状态。系统时间、视频、异步加载和未受种子控制的粒子等可能影响复现。桌面 WebGPU 覆盖桌面 Player 的渲染路径，浏览器和移动设备仍需单独测试。Editor 内启动采集使用现有 macOS / Linux 子进程支持。

## 自动验证

```sh
ctest --test-dir build -R '^genesis_regression_tests$' --output-on-failure
GENESIS_TEST_RHI=metal python3 -B tools/test_genesis_regression.py -v
```

第一条运行离线指标和基线保护测试。第二条同时使用真实 Player 和 Editor，复制 Relay Arena 到临时目录，分别注入 Lua 计算开销和材质变化，检查报警、基线保护及 Editor 三张预览图的显示。两项测试都不会修改仓库中的样例场景。
