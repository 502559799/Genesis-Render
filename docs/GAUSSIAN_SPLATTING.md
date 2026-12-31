# 3D Gaussian Splatting

GS-1 把点云加载、各向异性投影、球谐着色、跨点云排序和实例绘制接入主渲染器。桌面四个后端已做像素回读，已通过人工验收。[原分支评审](REVIEW_3DGS_GPU_STUDIO_RENDERER.md)记录了移植前的基线和问题。

## GS-3 可见性与性能验收

GS-2 已通过人工验收。GS-3 在投影后压紧可见索引，后续排序和四顶点实例绘制使用 GPU 生成的间接指令。每个深度组保留独立的排序和计数。全剔除时实例数为零，关闭排序时仍按提交顺序压紧。相同深度的点在不同工作组之间也保留原有次序。

### 复测

在启用 Metal 和测试的 macOS Release 构建中运行。真实扫描取自 Niantic 的 [Horned Lizard](https://github.com/nianticlabs/spz/tree/467602e5fb483717f1b83a7cc3b63a11d1f1b6ab/samples)，786,233 点、三阶球谐。下载文件保留在构建目录，仓库不包含该外部样例。已有文件可跳过下载。

```sh
mkdir -p build/gs3
curl -fL https://raw.githubusercontent.com/nianticlabs/spz/467602e5fb483717f1b83a7cc3b63a11d1f1b6ab/samples/hornedlizard.spz -o build/gs3/hornedlizard.spz
echo 'a076ca6aeb9f1a8fe52526f4a7c381fe8fffec60c0d7eb64b45532189b64bc6a  build/gs3/hornedlizard.spz' | shasum -a 256 -c -
cmake --build build --target GenesisGaussianBenchmark GenesisTests -j 10
./build/bin/genesis_tests --filter gaussian --all-backends
./build/bin/genesis_gaussian_benchmark build/gs3/hornedlizard.spz build/gs3/hornedlizard
./build/bin/genesis_gaussian_benchmark dense build/gs3/dense
./build/bin/genesis_gaussian_benchmark sparse build/gs3/sparse
./build/bin/genesis_gaussian_benchmark hierarchy build/gs3/hierarchy
```

1. 打开 `build/gs3/hornedlizard-{0,30,59}.png` 三个视角，检查蜥蜴背刺、前爪与石台交界。相机应沿弧线移动，三张图应有明显视差。此次可见数分别为 586,981、594,565、600,845，各帧的 `drawn` 等于 `visible`。
2. `dense` 和 `sparse` 均提交 100 万个输入点，应分别绘制 1,000,000 和 100,000 个实例。`hierarchy` 应绘制 1,048,577 个实例，覆盖三级扫描。工具会检查合成场景的实例数、间接绘制次数、预算和相机是否移动，异常时返回非零。
3. 查看四后端专项结果。全剔除、密集切换稀疏、关闭排序、跨深度边界、预算回退和强制 GPU 失败都应通过。macOS OpenGL 4.1 走 CPU，Metal、Vulkan（MoltenVK）和原生 WebGPU 执行计算。此处未验证原生 OpenGL 4.3 计算、浏览器或移动端。

可选录制会额外写入约 475 MiB 的原始帧。录制和视频编码不参与下表性能测试。视频按 24 fps 播放，画面一致性用编码前的 RGBA 判断。

```sh
./build/bin/genesis_gaussian_benchmark build/gs3/hornedlizard.spz build/gs3/orbit --sequence
ffmpeg -f rawvideo -pixel_format rgba -video_size 1920x1080 -framerate 24 -i build/gs3/orbit.rgba -an -c:v libx264 -crf 15 -pix_fmt yuv420p -movflags +faststart build/gs3/HornedLizard-GS3.mp4
```

### 实测结果

Apple M4 Max，macOS Release，Metal。[基准程序](../tools/benchmark_gaussian.cpp)以固定轨迹绕原点移动相机，合成场景固定相机和随机种子 42。每个场景、每个版本独立启动进程，三轮按 GS-2 / GS-3、GS-3 / GS-2、GS-2 / GS-3 交替运行。每轮预热 8 帧，取随后 60 帧的 P50 和 P95，下表为各指标的三轮中位数，单位为毫秒。计时从提交点云到同步回读 RGBA，含等待与读回，排除解码、相机更新和写文件。首帧单列，包含首次上传与管线准备，受系统着色器缓存影响。

| 场景 | GS-2 首帧 → GS-3 | GS-2 P50 → GS-3 | GS-2 P95 → GS-3 |
|---|---:|---:|---:|
| 1920×1080，Horned Lizard | 51.313 → 43.666 | 4.916 → 4.614 | 6.048 → 6.044 |
| 512×512，100 万点全部可见 | 33.721 → 32.291 | 3.749 → 3.721 | 4.157 → 4.065 |
| 512×512，100 万点中 10% 可见 | 24.379 → 20.337 | 2.253 → 1.144 | 2.846 → 1.368 |

GS-2 对照在隔离目录以原管线及着色器重建。两版均用修正过相机脏标记的同一轨迹，三轮每场景各取第 0、30、59 帧，共 27 对原始 RGBA 全部逐字节相同。单独录制的实扫轨迹也逐帧对比了全部 60 帧，497,664,000 字节完全一致。稀疏场景 P50 降低约 49%，实扫降低约 6%，实扫 P95 和密集场景 P50 基本持平。不同场景的覆盖面积、重叠度与相机运动会改变结果。

扫描场景 GS-3 解码时间中位数 151.306 ms，单槽截图时点云 GPU 缓冲占用 305,846,528 字节（291.7 MiB）。进程峰值 RSS 中位数由 1,157,726,208 变为 1,158,103,040 字节，基本持平。RSS 包含 CPU 资源及读回等开销，不能用来推断显存峰值。压紧减少后续计算和绘制量，临时缓冲仍按允许的最大输入点数分配。

最终回归中，四后端高斯专项 39 项、1,015 条断言全部通过，零跳过。全量共运行 959 项，47,931 条断言，零失败，22 项因后端能力或专属平台条件跳过。CTest 14/14 通过。两套 GPKG 在原工程移走后，四后端逐一对照源场景 PNG，8 对均一致。

### 预算与计数

- `RenderSettings::gaussian_gpu_budget_bytes` 可指定字节上限。默认值 0 表示按设备类别选取桌面 512 MiB、移动 128 MiB。这是引擎的点云缓冲预算，不代表实时可用显存。按各视图和深度组的最大容量为所有在途帧槽预留空间，同时检查单绑定大小、调度和 uniform 上限。预算紧张时优先清理闲置缓存及过大前缀；仍无法容纳时，`Auto` 整组回退到 CPU 并记录原因，`Gpu` 明确失败。
- 同一份点云按版本、点数与球谐前缀复用。首次上传只取 `max_splats` 指定的前缀，关闭球谐或颜色时无需对应 SH 数据。统计 `gpu_buffer_bytes` 包括活跃缓存和已分配的临时缓冲，不含驱动开销、待延迟回收对象、CPU 副本和未分配的预留槽位。
- 交互帧不等待 GPU 回读，`visible_known=false` 时查看输入数、`indirect_draws` 和缓冲占用。同步截图在已有等待结束后读取每组 16 字节绘制命令。`visible` 按准备的组累计，`drawn` 按实际绘制次数累计；同一组被绘制多次时两者可不同。

## 移动端分层 LOD

低点数时，直接读取扫描文件的前 N 个点可能丢掉整片背景。移动导出可先将同一份 SPZ 整理为逐层增加细节的点序。运行时只改变送入投影和排序的前缀长度，复用已有上传缓存。导出上限和运行时距离均默认关闭。

### 如何使用

1. 在 **Game Center → Export mobile** 中将 **SPZ LOD cap** 设为每份点云的导出上限，例如 `200000`。保留 0 即按原方式导出。也可以执行下方 CLI 预检。只有启用这项转换时，构建机器的 Python 才需要安装 NumPy。
2. 在组件 Inspector 设置 **Point limit**（`max_splats`）。0 使用导出后的全部点。低端机可以把 20 万点的资产限制成 10 万点，避免把每一档都打包一份。只改该字段不会减少文件大小和 CPU 解码量。
3. 在 Inspector 设置 **LOD distance**（`lod_distance`），单位为世界坐标。第一次降档以相机到实体原点的距离为准。设为 2，20 万点上限在距离小于 2、达到 2、4、8 时分别选 20 万、10 万、5 万和 2.5 万点。奇数向上取整。正交相机和距离为 0 的设置始终遵守原有点数上限。CPU、GPU 分别按各视图和实体使用同一规则，先选点再检查 GPU 预算。
4. 在已保存的场景上导出。将相机从近处拉远再移回，核对 `lastGaussianStats().selected`。它统计剔除前的输入数，`total` 仍是解码后点数，`visible` 仅在已知时有效。跨阈值会直接切换，当前没有渐变和滞回。编辑器直接打开原始资产时沿用原文件点序。请在导出包内验收分层画质。

```sh
python3 -B tools/genesis_cli.py export-mobile /path/to/game.gpkg --platform android --splat-lod 200000 --check-only
python3 -B tools/genesis_cli.py export-mobile /path/to/game.gpkg --platform ios --splat-lod 200000 --check-only
python3 -B tools/test_mobile_export.py -v
./build/bin/genesis_tests --filter gaussian --all-backends
```

[移动导出脚本](../tools/mobile_splats.py)在临时 GPKG 中重排场景组件引用的 SPZ。它用位置中位数和半径中位数压缩远景坐标的范围，构建十层八叉树。每个单元保留不透明度和估算投影面积乘积最大的点。父层复用子层中的代表点。同一组索引同时搬移位置、不透明度、颜色、尺度、旋转和球谐字节。预处理只在导出时执行，设备无需 Python 或八叉树。

支持无附加扩展的 SPZ v1–3，原始或 gzip 数据，0–3 阶球谐，单文件至多 400 万点。共享文件只转换一次。场景引用设置 `sort=false` 时拒绝重排，防止改变手工指定的合成顺序。仅从脚本或独立图节点读取的文件不参与自动收集。PLY 和 SPLAT 不自动重排。对未按重要性排序的原始文件打开距离选档仍会看到原始前缀的缺失。多实例、多个深度组共用预算，导出上限无法保证整帧一定走 GPU。

### 双端真机复测

沿用上文 Horned Lizard 的 50 万点子集（NumPy `default_rng(42).permutation(786233)[:500000]`），保留三阶球谐。旧版依次截取随机前缀，新版从同一子集导出 20 万点分层包。GPKG 从 13,666,335 字节降至 4,660,415 字节，减少 65.9%。移动端 GPU 专项预算仍为 128 MiB。以下为三轮中位数，每档至少预热 1.4 秒、沿相同弧线运动测量 5 秒。FPS 按完成的引擎帧计算。

| 点数和渲染尺寸 | Redmi Note 9 Pro，旧 → 新 FPS | iPhone 14 Pro，旧 → 新 FPS | 新版 P95 毫秒，Redmi / iPhone |
|---|---:|---:|---:|
| 5 万，宽高各半 | 59.85 → 58.02 | 59.95 → 59.95 | 18.08 / 17.71 |
| 10 万，宽高各半 | 48.10 → 40.45 | 59.95 → 59.95 | 25.31 / 17.61 |
| 20 万，宽高各半 | 27.27 → 25.66 | 59.96 → 59.95 | 39.49 / 17.67 |
| 10 万，原生 | 33.65 → 18.50 | 59.95 → 59.95 | 54.80 / 17.65 |
| 20 万，原生 | 18.24 → 13.67 | 59.95 → 59.95 | 73.77 / 17.57 |

以同机、同视角、宽高各半的 50 万点 GPU 截图为参考，10 万点的 8 位 RGB 平均绝对误差在 Redmi 从 51.42 降至 8.48，iPhone 从 51.91 降至 8.36。低点数仍会损失眼睛、背刺等细节。保留较大的高斯点后覆盖像素增加，Redmi 原生 10 万点的整帧 GPU 时间从 29.69 升至 53.97 ms。该机建议先试 1200×540、5 万至 10 万点。iPhone 可试 2556×1179、20 万点。

每端 3 轮、每轮 9 个窗口，含远近切换、重复测量和分辨率下限检查。共 13,362 帧，全部使用 GPU 间接绘制。六次相机往返均按 20 → 10 → 5 → 2.5 → 5 → 10 → 20 万点切换。切换前已预热各档。短测的系统热状态均正常，未覆盖首次大缓存扩容、长时间发热、其他扫描资产或完整游戏。首版以画质、可控的输入量及包体为重点，未引入自动设备分级。

## 移动端大点裁剪

在点云组件的 Inspector 调整 **Large splat sigma**，或在场景的 `components.gaussian_splat` 中设置 `"large_splat_sigma": 2.0`。范围为 1.5–3.33，值越小，裁掉的外围越多。默认 3.33 沿用原有覆盖范围，保存时省略该默认值。此参数按点云生效，可与点数上限、距离 LOD 分开使用，当前不会根据设备自动切换。

CPU 和 GPU 投影先应用透明度阈值及半径上限。仅当投影短轴半径超过 12 个渲染像素时，才按相同比例缩小两个半轴与采样范围，短轴半径最低保留 12 像素。保留区域中的高斯分布不变，裁掉的外围可能露出后方内容。透明度上限较低时，裁剪按未封顶的不透明度计算，再应用上限。投影中心落在屏幕外时，额外检查旋转四边形的包围盒，完全在外的点跳过球谐求值及后续绘制。

### 复测方法

1. 使用上文同一份 Horned Lizard 20 万点分层包。相机垂直视场角 45°，位置为 `(1.8 sin θ, 0.65, 1.8 cos θ)`，看向原点。关闭动态分辨率、天空盒、IBL、阴影和色调映射，保留三阶球谐、排序和深度测试，关闭点云的 `srgb_to_linear`。
2. 将 `max_splats` 设为 200000，分别用 `lod_distance` 1.5、2.5、0.8 选出 10 万、20 万、5 万点。在同一点数和分辨率下切换 σ。每档预热至少 1.4 秒，随后 5 秒内 θ 从 0 增加到 0.65 弧度，测量结束后固定在 0.325 弧度截图。每轮首尾重复原生 10 万点默认档。
3. 检查 `selected` 在调整 σ 时保持不变，比较眼睛、背刺、脚下阴影和背景植被。向屏幕边缘移动点云，仍伸入画面的细长点应保留。撤销参数修改，保存重开，确认能恢复默认画质。用 `./build/bin/genesis_tests --filter gaussian --all-backends` 检查 CPU 回退、GPU 路径以及低透明度上限。

### Redmi Note 9 Pro 实测

下表为 Vulkan 三轮中位数，整帧 GPU 耗时每 6 帧抽样一次。色差按同机、同机位、同点数和同分辨率的默认档计算，为 8 位 RGB 平均绝对差。每个分辨率组的默认档与上一版分层 LOD 截图逐像素一致。

| 场景尺寸 | 点数 | σ | FPS | P95 帧时间 ms | 整帧 GPU ms | 平均色差 |
|---|---:|---:|---:|---:|---:|---:|
| 2400×1080 | 10 万 | 3.33 | 18.47 | 54.98 | 53.97 | 0 |
| 2400×1080 | 10 万 | 2.4 | 25.19 | 40.65 | 39.75 | 0.89 |
| 2400×1080 | 10 万 | 2.2 | 27.07 | 37.66 | 36.85 | 1.40 |
| 2400×1080 | 10 万 | 2.0 | 28.86 | 35.34 | 34.66 | 2.11 |
| 2400×1080 | 10 万 | 1.8 | 30.74 | 33.19 | 32.56 | 3.07 |
| 2400×1080 | 10 万 | 1.5 | 33.49 | 30.40 | 29.85 | 5.21 |
| 2400×1080 | 20 万 | 3.33 → 2.0 | 13.67 → 18.74 | 73.76 → 53.98 | 73.01 → 53.26 | 1.85 |
| 1200×540 | 10 万 | 3.33 → 2.0 | 40.46 → 48.81 | 25.27 → 21.21 | 24.73 → 20.44 | 1.42 |
| 1200×540 | 5 万 | 3.33 → 2.0 | 57.89 → 59.85 | 18.34 → 18.74 | 17.25 → 13.20 | 1.99 |

原生 10 万点在 1.8σ 下三轮平均帧率为 30.66–30.82 FPS，P95 帧时间接近 30 FPS 的 33.33 ms 预算。固定机位有 10.85% 的像素至少一个通道变化超过 8 级，2.0σ 时为 5.49%。如果还需要给游戏逻辑和其他渲染留出时间，可先试 1200×540、10 万点、2.0σ。原生 20 万点即使裁到 2.0σ 也未达到 30 FPS。

### iPhone 14 Pro 与验证范围

iPhone 14 Pro 使用 Metal，原生 2556×1179，宽高各半时为 1278×590。各档三轮帧率中位数为 59.95–59.96 FPS。原生 10 万点从 3.33σ 调到 1.8σ 后，P95 帧时间由 17.34 变为 17.41 ms，平均色差为 3.20。整帧 GPU 时间由 11.74 变为 14.22 ms，同轮末尾重新测量 3.33σ 为 14.27 ms。固定测试顺序下默认档自身也有波动，无法据此判断 GPU 节省或功耗变化。这台设备建议保留默认画质。

首批 iPhone 截图受到系统画中画遮挡，整批数据已排除。复测后，默认原生 10 万点与上版截图的 RGB 平均绝对差为 0.14，单通道最大差为 2，其他三个默认档逐像素一致。桌面 Metal 的 10 万点基准在第 0、30、59 帧与上版逐像素一致。

最终两端各 3 轮，每轮 13 档，合计 78 个窗口、18,045 帧。所有采样帧均使用 GPU 投影和间接绘制，点数与预期一致，各档结束时系统热状态正常。仅验证了这一份实扫资产的短时表现，未覆盖长时间发热、功耗及完整游戏负载。

## GS-2 场景和编辑器验收

[示例场景](../assets/scenes/gaussian_studio.scene.json)用一个相机和一个点云实体展示双螺旋、环结和星点。可直接从工程根目录启动。

```sh
cmake --build build --target GenesisEditor GenesisPlayer GenesisTests GenesisEditorTests -j 10
./build/bin/genesis_editor --backend metal --workspace 3d --assets "$PWD/assets" \
  --scene "$PWD/assets/scenes/gaussian_studio.scene.json"
```

1. 在 3D 视口选择 **Double Helix**，按 **F** 聚焦，按 **5** 切换正交和透视。移动、旋转或缩放时，点云和选择框应一起变化。切到 **Game** 看主相机的画面。
2. 在 FileSystem 展开 `splats`，将 `genesis_gaussians.ply` 拖到 3D 视口空处。撤销一次应移除整个新节点，重做一次应恢复相同的点云和位置。也可双击资产在原点创建，或从添加节点菜单选择 **GaussianSplat3D** 后给 **Point cloud** 赋值。
3. 在 Inspector 调整 **Size**、**Opacity**、**Tint** 和 **Point limit**，试一次属性撤销。关闭场景树的眼睛，再打开，组件自身的 **Visible** 应保持原值。用另存为保存测试场景，重开检查资源路径、参数和位置。
4. 拖入一个测试文件的副本，将它赋给 **Point cloud**。替换磁盘上的副本，等待重导或点 **Reload**。写入损坏数据时，检查器应提示错误并保留上一次可用画面。修复文件后应更新。请保留仓库内置样例，使用副本做破坏性测试。
5. 点 **Export .gpkg** 导出，使用 Player 打开。独立图节点可在 **Pipeline** 的 **Visual graph** 里添加 **Gaussian Splats**，选择资源并连接输出。要叠加场景，请把 **Scene Geometry** 的颜色接到它的 **Background** 输入。

用以下命令可重复独立交付验证。脚本在临时目录复制场景、导出两个包、移走整个临时工程，再对每个后端启动一个挂载空目录的 Player。它对比打包前后的 PNG，并验证双螺旋有可见内容，混合场景中左侧红色点来自 ECS 的 SPLAT，右侧蓝色点来自独立节点的 SPZ。机器只有部分后端时可加 `--backends metal`。

```sh
python3 tools/test_gaussian_studio.py
./build/bin/genesis_player --backend metal --package build/gs2-acceptance/GaussianStudio.gpkg
./build/bin/genesis_player --backend metal --package build/gs2-acceptance/MixedSources.gpkg
```

### 组件与资源

```json
{
  "name": "Double Helix",
  "transform": { "position": [0, 0, 0] },
  "components": {
    "gaussian_splat": {
      "path": "splats/genesis_gaussians.ply",
      "depth_test": true,
      "srgb_to_linear": true,
      "size_scale": 1.0,
      "opacity_scale": 1.0,
      "max_splats": 0
    }
  }
}
```

- C++ 组件为 `ECS::GaussianSplatComponent`，反射名称为 `GaussianSplat`。兼容读取 `gaussian` 和 `source_path`，写回统一使用 `gaussian_splat.path`。相对路径和 `res://` 指向资源根。场景和撤销快照共用[字段定义](../src/genesis/scene/gaussian_splat_json.hpp)。`tree_visible` 由层级计算，导出运行包时烘焙有效可见性。
- 组件跟随世界变换，默认启用深度测试、sRGB 转线性、各向异性、球谐和深度排序。`max_splats=0` 表示不限制点数。每个视图的 ECS 点云和手动提交按深度状态合并。编辑器和主相机使用各自的投影矩阵和目标分辨率，各次计算使用独立的临时缓冲。
- 图中的 **Scene Geometry** 在 **Transparent** 层绘制场景点云。**Gaussian Splats** 只读取节点显式指定的一个资产，在可选底图上合成，不读取场景深度，也不重复收集实体。显式指定已存在于场景的同一资产会绘制两次。
- 组件和图节点共用按路径索引的文件缓存。重导事件会使对应缓存失效，外部文件每 30 个渲染帧检查一次修改时间。只有新文件成功解码才会替换 CPU 数据和 GPU 资源。导出时按包内路径去重并验证实际复制的文件，缺失或损坏会导致导出失败。初次加载和重载仍同步解码，大文件可能使当前帧停顿。
- 桌面验收环境为 Apple M4 Max、macOS Release。专项 31 项、637 条断言通过，四个后端均无跳过。编辑器 947 条检查通过，包含拖放所用的创建命令、撤销重做、复制删除、保存重开、源文件移走后的包内路径及像素验证。两套场景各在 Metal、Vulkan、OpenGL、WebGPU 上比较，同一后端打包前后 960×640 的 PNG 均逐字节相同。原生 WebGPU 使用 wgpu-native，浏览器和移动端不在本轮验收范围。

## GS-1 核心渲染验收

在已配置的工程根目录运行以下命令。默认构建可以直接使用仓库里的着色器产物。

```sh
cmake --build build --target GenesisDemo GenesisTests -j 8
./build/bin/genesis_demo --backend metal --scene gaussian
```

1. 内置样例有 12,000 个点。画面应显示青色和粉色双螺旋、橙黄色环带及外围星点。关闭 **auto orbit** 固定视角。
2. 在 **projection** 中切换 **GPU only** 和 **CPU only**。观察同一视角下的轮廓、遮挡和透明度。**Last frame** 显示上一帧的执行路径。GPU 显示输入点数、间接绘制次数和缓冲占用，CPU 显示提交实例数、可见数和投影、排序耗时。将 **GPU MiB (0 = auto)** 调为 1，**Auto** 应整组回退 CPU 并显示预算原因。恢复为 0 后可重新走 GPU。
3. 调整 **size**、**opacity** 和 **max radius**。取消 **depth sort** 可以观察输入顺序对重叠区域的影响。**max splats** 为 0 时使用全部输入。
4. 使用 **Load** 加载本地文件。加载失败时面板显示原因，并保留上一次成功加载的点云。内置样例只有零阶球谐，观察视角相关颜色需要带高阶系数的文件。

也可以单帧导出无界面图片。将 `--backend` 换成 `vulkan`、`webgpu` 或 `gl` 可选择其他已编译后端。

```sh
./build/bin/genesis_demo --scene gaussian --backend metal --gaussian-compute gpu \
  --headless --no-ui --frames 1 --width 960 --height 640 --screenshot build/gs-gpu.png
./build/bin/genesis_demo --scene gaussian --backend metal --gaussian-compute cpu \
  --headless --no-ui --frames 1 --width 960 --height 640 --screenshot build/gs-cpu.png
./build/bin/genesis_demo --backend gl --scene gaussian --gaussian-compute auto
./build/bin/genesis_demo --backend metal --splat /path/to/scene.spz
```

| 模式 | 行为 |
|---|---|
| `auto` | 优先 GPU 计算。设备能力、绑定范围、调度或分配条件不满足时，整组改用 CPU 并记录原因。 |
| `gpu` | 强制计算路径。不能执行时记录失败，截图命令返回非零，不输出本次图片。 |
| `cpu` | 在 CPU 上投影和排序，仍由 RHI 光栅化。 |

计算路径需要每组支持 256 个线程、每阶段至少 5 个存储缓冲绑定、320 字节动态 uniform 及间接绘制和调度能力。每组最多调度 65,535 个工作组，还受设备单个缓冲绑定上限限制。两条路径都需要绘制着色器，光栅管线创建失败会通过 `lastGaussianStats()` 和 `renderAndCapture()` 报告。

## 资源与接口

| 格式 | 支持范围 |
|---|---|
| 标准 PLY | ASCII、二进制小端和大端。支持 3DGS 属性及普通彩色点云。3DGS 使用对数尺度、logit 不透明度、四元数和 0–3 阶球谐。 |
| SuperSplat 压缩 PLY | 按块解码位置、旋转、尺度、颜色和可选的高阶球谐。 |
| `.splat` | antimatter15 的 32 字节记录。 |
| `.spz` | v1–v3，支持 gzip 和原始 NGSP。v4 多流格式暂不支持。 |

`tools/gen_gsplat.py` 将线性标准差取对数后写入 PLY。用下列命令可重建内置样例。

```sh
python3 tools/gen_gsplat.py assets/splats/genesis_gaussians.ply --count 12000
```

将点云保存在场景或应用对象中。加载一次，每帧在渲染前提交。渲染器借用指针，调用方必须让点云在本帧渲染结束前保持有效且不变。

```cpp
// cloud is a persistent Genesis::Gaussian::GaussianSplatCloud.
std::string error;
if (!cloud.load(path, &error)) return false;
auto settings = Genesis::Gaussian::SplatSettings::gsplatExact();
settings.depth_test = true;
settings.srgb_to_linear = true;  // for sRGB source colours in a linear scene

// Repeat this call before each frame.
render.submitGaussianCloud(&cloud, settings);
```

- 透视和正交相机均使用当前投影矩阵。投影中心包含 TAA 抖动。三维协方差通过模型、视图及投影的雅可比变换映射为屏幕椭圆。球谐方向在模型局部空间求值。
- 相同深度测试策略的多份点云统一排序。只要组内有一份要求排序，整组就按从远到近的顺序稳定排序，同键保留提交顺序。每个实例携带自己的 `alpha_cutoff` 和 `max_alpha`。先绘制开启深度测试的组，再绘制关闭深度测试的组。两组都使用预乘透明度且不写深度。
- Forward、FrameGraph 和 PipelineGraph 的主视图透明层共享一次准备结果。场景透明网格先绘制，随后绘制点云。网格与点云还没有逐片元交错排序。独立的 `GaussianSplats` 图节点也使用 EWA。旧的 `record()` 保留兼容路径。
- `total` 统计应用上限前的输入数，`drawn` 是各绘制调用累计提交的实例数。GPU 路径跳过被剔除的实例，`visible_known=false` 时 GPU 部分的实例数尚未回读。投影和排序的 CPU 计时不能用作 GPU 耗时。每帧重新初始化统计。

## 排序、内存与验证

CPU 与 GPU 使用相同的 24 位深度键。CPU 对小数组做稳定排序，对大数组做两轮 12 位基数排序。GPU 最多做四轮 6 位基数排序。若整个深度组的包围盒经保守变换和误差扩展后最高 6 位仍相同，可省去末轮。首轮直方图忽略剔除项，前缀和末尾的哨兵得到可见数。后续轮次按可见数间接调度。每个桶的 256 位掩码统计当前线程之前的有效位，获得稳定的写入位置。最后一轮直接写入绘制实例。这样不依赖硬件子组宽度。每个实例通过四顶点三角带绘制。

静态输入按点云对象和版本缓存，临时缓冲按帧槽和帧内各视图的深度组复用。每 60 帧检查一次，超过 180 帧未用的资源进入延迟释放队列。按恰好 100 万点、两帧槽估算，主要 GPU 缓冲从评审分支的约 480 MB 降到约 352 MB。计算式为每点 64 字节静态输入，加上每槽 64 字节投影、16 字节双缓冲键值和 64 字节实例。三阶球谐另需约 180 MB。该估算不含直方图、对齐、扩容、CPU 副本和驱动开销。

```sh
./build/bin/genesis_tests --filter gaussian --all-backends
ctest --test-dir build --output-on-failure
```

常规 CTest 以 `--no-window` 运行单元测试。需要另跑第一条命令才能验证实际 GPU 路径。专项覆盖着色器注册与载荷、WGSL 模块校验、格式解码及截断、跨点云遮挡、513 个同深度点跨工作组排序、2 万点多级扫描、旋转三阶球谐、正交投影、点云重载及空帧重置。

Apple M4 Max，macOS Release，关闭着色器重建。GS-1 验收时，22 项专项测试共 449 项断言通过，零跳过。Metal、Vulkan（MoltenVK）、原生 WebGPU 均实际执行 GPU 计算。192×144 内置样例的 RGB 平均绝对误差均为 0.00164，按 0–255 计，参考图为各后端自己的 CPU 路径。OpenGL 4.1 自动回退至 CPU，强制 GPU 截图实测退出码为 3。未验证浏览器、移动端和原生 OpenGL 4.3 计算。

同一台机器用固定随机种子生成零阶球谐、三轴不同尺度的小点，512×512，深度测试和排序开启。每轮预热 4 帧后取 11 帧中位数，表内为两轮范围。计时从提交到同步回读，排除文件解码和首次上传。对照为 [7f81a0c](REVIEW_3DGS_GPU_STUDIO_RENDERER.md) 重新生成着色器后的隔离构建。

| 点数与视野内比例 | 原分支 GPU | GS-1 GPU | GS-1 CPU |
|---|---:|---:|---:|
| 1.2 万，100% | 0.65–1.38 ms | 0.52–1.14 ms | 0.82–0.98 ms |
| 10 万，100% | 0.91–0.97 ms | 0.73–0.84 ms | 1.74–2.11 ms |
| 100 万，100% | 3.99–4.00 ms | 3.66–3.69 ms | 19.86–20.25 ms |
| 100 万，10% | 2.41–2.44 ms | 2.191–2.194 ms | 3.59–3.61 ms |

上述性能数据使用 Metal。小场景波动较大。真实扫描、高阶球谐、相机运动和大面积重叠都会影响耗时。当前版本的移动相机结果见[GS-3 实测结果](#实测结果)。

## 着色器复现范围

8 个点云着色器位于 [scene](../src/genesis/renderer/shaders/scene)，包含 `gaussian_splat.vert`、`gaussian_splat.frag` 及 6 个 `gsplat_*.comp`。排序与最终实例写入共用 [gsplat_scatter.h](../src/genesis/renderer/shaders/common/gsplat_scatter.h)。GS-3 新增间接调度着色器，当前注册表含 83 个着色器。点云的 GLSL、SPIR-V、MSL 和 WGSL 已单独生成并验证。

本机的 Naga WASI 版本在重建旧的 `anim/skinning.comp` 时报告 `Unsupported relational function: IsInf`，无法一次性重新生成全部 WGSL。该限制不影响本次 8 个着色器的生成，或使用仓库现有产物的构建。详见[蒙皮着色器验证记录](P21_MOTION.md)。使用不完整工具链时，将实验性生成输出到独立目录，避免覆盖已有 WGSL。
