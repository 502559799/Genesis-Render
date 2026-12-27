# M2-1 GPU 压缩纹理

[Texture Lab](../assets/scenes/texture_lab.scene.json) 使用同一台相机、六块平面和 Unlit 材质对照三种编码。左列渐变图适合观察色带，右列山景适合观察树梢、云层和太阳边缘。旧场景的图片、材质槽、场景格式和包格式保持兼容。只有选择 KTX2 资产时才启用这条导入路径。

## 人工验收

在仓库根目录运行下列命令。

```sh
cmake --build build --target GenesisEditor GenesisPlayer GenesisTests -j 6
./build/bin/genesis_editor --assets assets --backend metal --workspace game --scene assets/scenes/texture_lab.scene.json
```

1. 在 **Game** 看三行。第一行 PNG 是对照，第二行 ETC1S 优先节省空间，第三行 UASTC 优先保留细节。小色差正常。三行应方向一致、能看到山景细节，无整块黑白、错位或远处突然变黑。
2. 在 **Scene** 依次选择 `01 PNG Gradient`、`02 ETC1S Gradient`、`03 UASTC Gradient`。在 **Inspector → MeshInstance3D → Material Texture Maps → Albedo / BaseColor** 查看实际 GPU 格式、尺寸、mip 层数和 KiB。双格式可用的设备上，三张均为 512×512、10 级。下表给出本机预期值。
3. 在 **Pipeline → RHI** 找到 **KTX2 / Basis Universal**，核对当前设备可用格式。切换后端时，退出后把启动参数改成 `--backend gl`、`vulkan` 或 `webgpu`。每张贴图最终选用的格式以 Inspector 为准。
4. 将 `textures/uv_gradient.uastc.ktx2` 从 FileSystem 拖到第二行渐变材质的 BaseColor。双格式设备上，显示应从 ETC2 变成 ASTC。撤销后恢复 ETC2。也可把同一张图放进数据槽，检查 `SRGB` 变成 `UNORM`。
5. 用 **Export .gpkg** 导出再打开，确认三行仍然可见。移动端验收时横屏查看同一包，建议在设备上观察首次加载、持续运行和切回前台。

| 节点 | 本机 Metal、Vulkan、WebGPU | 纹理数据量 | 本机 OpenGL 4.1 |
|---|---|---:|---|
| 01 PNG Gradient | RGBA8_SRGB | 1365.3 KiB | RGBA8_SRGB |
| 02 ETC1S Gradient | ETC2_RGB8_SRGB | 170.7 KiB | RGBA8_SRGB |
| 03 UASTC Gradient | ASTC_4x4_SRGB | 341.4 KiB | RGBA8_SRGB |

## 怎么选择和制作

- 普通不透明底色、背景、大批道具可先试 ETC1S。渐变、法线、细线和近景优先试 UASTC。法线、粗糙度等数据图使用 `--linear`。精确查表、像素值敏感的蒙版和 UI 字形建议保留无损源图。
- KTX2 是容器。ETC1S 和 UASTC 是可跨设备转码的编码。ETC2 和 ASTC 是 GPU 可以直接采样的块压缩格式。mip 是同一张图逐级缩小的版本，远处可直接采样较小版本。
- 仓库提供已编码的样例。另制纹理时安装 [Basis Universal CLI](https://github.com/BinomialLLC/basis_universal/tree/v1_60)，或向工具传入 `--encoder /path/to/basisu`。桌面、Web 和移动播放器只依赖随引擎编译的转码与解码库。

```sh
python3 tools/genesis_ktx2.py assets/textures/uv_gradient.png build/color.etc1s.ktx2 --codec etc1s
python3 tools/genesis_ktx2.py assets/textures/uv_gradient.png build/color.uastc.ktx2 --codec uastc
python3 tools/genesis_ktx2.py assets/textures/panel_normal.png build/normal.ktx2 --codec uastc --linear
```

将生成的文件放入项目的 `textures/` 目录。场景可以直接写 `"textures": {"base_color": "textures/color.uastc.ktx2"}`。底色、法线等不同色彩含义的槽会分别缓存。替换文件后沿用已有的资源重载和失效机制。glTF 支持 `KHR_texture_basisu` 的外部 .ktx2、buffer view 和 Base64 内嵌图。需要合并不同物理材质通道时仍会展开并重新打包。

## 格式选择和边界

| 文件内容 | 设备支持时 | 其他路径 |
|---|---|---|
| ETC1S + BasisLZ | 不透明使用 ETC2 RGB，含透明度使用 ETC2 RGBA | 仅有 ASTC 时用 ASTC 4×4 |
| UASTC LDR 4×4，可带 Zstd | ASTC 4×4 | 仅有 ETC2 时按透明通道选择 RGB 或 RGBA |
| 原生 ETC2 RGB8、RGBA8 或 ASTC LDR 4×4、6×6、8×8，可带 Zstd | 原格式上传 | 原格式不可用时由 CPU 解码到 RGBA8 |
| RGBA8 UNORM、sRGB，可带 Zstd | RGBA8 | 颜色空间由材质槽决定 |

- 只支持单张二维 LDR 纹理。不接收裸 .basis、HDR、数组、立方体、体纹理或任意 ASTC 块尺寸。源文件和单级声明的解压大小各自上限为 256 MiB，源图单边上限为 16384。先校验所有级别的索引、范围和块大小，损坏的索引会使整个文件被拒绝。
- 默认单图目标链上限为 256 MiB。GPU 加载时，按设备尺寸和目标字节数选择文件中能容纳的最高分辨率及其后续 mip，再解码或转码。可用 `Ktx2::prepare` 的 `byteLimit` 收紧单图上限。这项限制只覆盖目标数据，文件、转码器和临时缓冲另计。CPU 预览仍读取原始第 0 级。
- 两种硬件格式均不可用时转为 RGBA8。WebGPU 每次选择起始 mip 时检查块对齐，未对齐时按 RGBA8 重新核算占用。导入沿用现有 mip，建议离线生成完整链。缺少合适的 mip 时返回加载失败。
- GPU 纹理或上传缓冲创建失败时，只要设备未丢失，就尝试复用已准备好的更小 mip。已提交的 GPU 工作不会自动重放。纹理缓存按最终实际尺寸和级数计量。这项处理独立于全局缓存淘汰及系统内存警告，恢复前台也不会自动把已降级的图换回原分辨率。
- 材质缓存按物理路径或内嵌数据身份与颜色空间复用。原生格式只在需要时解开 Zstd，Basis 在首次加载时按设备转码。Metal 和 Vulkan 用一次临时缓冲和提交上传全链，OpenGL 和 WebGPU 按级直接写入。转码有首次加载 CPU 成本，尤其要关注大量资源同时首次出现的场景。
- CPU 图片接口和缩略图按需解码第 0 级。GPU 压缩针对材质采样和原生纹理创建，普通 CPU 图像处理、自动重打包通道、渲染目标和动态写入没有压缩节省保证。

## 本机测量

Apple M4 Max，Release，固定 960×540，预热 30 帧，采样 90 帧。每轮独立启动 Player，只载入同一编码的渐变和山景两张图，六个平面复用它们。三个版本都是 4 次绘制、24 个三角形。下表中的纹理字节按每个 mip 和实际块大小累计，含最小 mip 的完整块。显存分配器的页对齐、临时缓冲、驱动开销和 CPU 缓存另计。

| 编码 | 两张源文件合计 | 两张纹理含 mip 的数据量 | 相对 RGBA8 节省 | 对 PNG 整帧 RGB 平均绝对误差，0–255 | SSIM |
|---|---:|---:|---:|---:|---:|
| PNG | 130,699 B | 3,757,388 B | 0 | 0 | 1 |
| ETC1S → ETC2 RGB | 73,992 B | 469,744 B | 87.5% | 1.2428 | 0.989909 |
| UASTC → ASTC 4×4 | 211,960 B | 939,488 B | 75.0% | 0.4305 | 0.991369 |

Metal、MoltenVK 和原生 WebGPU 的节省量和画面指标一致。Metal 三组 GPU 时间中位数分别约 0.0641、0.0641、0.0635 ms，样例负载很轻，不能据此推算游戏帧率增益。UASTC 的两张文件总量超过原 PNG。下载大小、运行时纹理占用与画质需要分别评估。两种编码均有损，单像素最大 RGB 通道误差分别达到 69 和 64。OpenGL 在这台机器上回退到 RGBA8，纹理节省量为零。

使用三行同时显示的验收场景，四后端源场景与同后端包截图的 RGB 最大差值均为 0。Metal 与 Vulkan、原生 WebGPU、Chrome WebGPU 的截图逐像素相同，OpenGL 最大通道差值为 1。浏览器中实际观察到 10、11 级 ETC2 RGB 和 ASTC 4×4 纹理创建。Android arm64-v8a 与 iOS arm64 已编译链接，调试 APK 已签名校验，两个移动构建的内置包与桌面导出的包逐字节一致。

## Android 真机实测

Redmi Note 9 Pro，Android 10，Adreno 618，Vulkan。驱动同时支持 ASTC LDR 和 ETC2。分组测试固定 2400×1080、相同 6 个平面和 4 次绘制。每个组合独立进程冷启动 3 轮，交错运行，表中为中位数。每轮启动后收集 3 个约 2 秒的连续窗口，应用热状态均为 normal。单独拍摄的三行混合场景仅供肉眼验收，未混入统计。

| 纹理数 | 编码 → GPU 格式 | 纹理 MiB | 进程 PSS MiB | 引擎启动 ms | KTX2 准备总计 ms | 提交 FPS |
|---:|---|---:|---:|---:|---:|---:|
| 2 | PNG → RGBA8 | 3.583 | 391.1 | 1402 | — | 59.95 |
| 2 | ETC1S → ETC2 RGB | 0.448 | 391.8 | 1392 | 35.5 | 59.93 |
| 2 | UASTC → ASTC 4×4 | 0.896 | 391.7 | 1395 | 42.7 | 59.85 |
| 24 | PNG → RGBA8 | 43.000 | 515.5 | 1536 | — | 59.90 |
| 24 | ETC1S → ETC2 RGB | 5.376 | 387.8 | 1478 | 70.5 | 59.90 |
| 24 | UASTC → ASTC 4×4 | 10.752 | 390.1 | 1815 | 158.3 | 59.98 |

- 两张源图为 512×512 渐变和 1152×384 山景。批量组给两张图各使用 12 条路径和独立材质，实际产生 24 个缓存项，画面保持一致。每张纹理都使用 sRGB。纹理列包含 mip 和尾部完整块，扣除 280 字节默认纹理。PSS 取启动后约 6.4 秒的单次进程快照，包含驱动等开销，不能当成显存或峰值，也不能把全部差值归因于纹理。
- 引擎启动从 SDL main 计至启动 tick 完成，包含场景加载，不含之前的系统启动和等待屏幕呈现。KTX2 准备含头部检查、首次转码器初始化、解压或转码，排除磁盘读取和 GPU 上传。PNG 走独立解码流程，未计入该项。24 张 UASTC 的启动中位数比 PNG 增加约 279 ms，仅凭准备时间无法解释全部差值。
- 18 轮启动后的采样窗口均未出现超过 33.33 ms 的提交间隔。场景轻且接近 60 Hz 上限，只能确认当前图片的 GPU 数据量分别节省 87.5% 和 75.0%。无法推断复杂游戏的帧率、发热或续航收益。
- 与同机 PNG 整帧对比，ETC1S 的 RGB 平均绝对误差为 0.733、SSIM 为 0.996623、最大通道误差为 84。UASTC 分别为 0.155、0.998345、52。整帧包含背景，局部细节还需放大检查。相同编码各次截图一致。

### 游戏运行中加载

先载入两张，再从 Lua 第 150 次 tick 开始调用同步的 `genesis.preload_texture` 加载另外 22 张。每种调度各测一轮，表中是包含加载的约 2 秒窗口内最长的两次帧提交间隔。通过加载前后 `gpu_texture_bytes` 与对应启动组逐字节对照，确认两种方式都实际加载了全部纹理。

| 编码 | 同一帧加载 22 张 | 连续 22 帧每帧加载 1 张 |
|---|---:|---:|
| PNG | 199.12 ms | 27.26 ms |
| ETC1S | 103.72 ms | 21.67 ms |
| UASTC | 186.66 ms | 27.21 ms |

集中加载时三组各有一次超过 50 ms，分帧时均无超过 33.33 ms 的间隔。分帧会延长全部资源就绪的时间，也无法保证单张大图满足 16.67 ms。建议在加载界面完成关键纹理准备，运行中分帧预热即将使用的贴图。当前调度由测试场景的 Lua 脚本控制，已有同步接口的行为保持不变。

### 降级、坏图与恢复

- 两级 RGBA8 + Zstd 测试图解压后合计 320 MiB。预算检查跳过红色的 8192² 第 0 级，实际显示绿色的 4096² 第 1 级，日志为 `first_mip=1 bytes=67108864`。该样例验证单图预算。
- 截断 KTX2 的 mip 索引被拒绝，损坏的材质显示白色兜底，右侧有效 ASTC 仍正常。换回有效包重启后，与此前同一 UASTC 基准逐像素相同。
- 后台再返回保持同一进程，纹理缓存仍为 939,768 字节，恢复后与之前截图 RGB 最大差为 0。恢复后第一个窗口出现一次 46.70 ms 间隔，第二个窗口恢复至 59.86 FPS、最长间隔 18.37 ms。
- 桌面 Vulkan 专项测试模拟了第 0 级纹理创建失败和第 1 级上传缓冲创建失败。确认中间纹理被释放，随后只提交一次，从正确的偏移上传 128×128 起的 8 级 mip。模拟设备丢失时没有再次尝试分配。
- 本机发送 Android `RUNNING_LOW` 后未观察到 `Genesis pressure`。未在手机上验证真实系统低内存回调、GPU 内存耗尽或进程被系统回收的路径。尚无 Mali 实机数据。

## iPhone 真机实测

iPhone 14 Pro，Apple A16 GPU，iOS 27.2.1，Metal，固定 2556×1179。诊断包通过启动参数选择内置对照包。先运行混合场景，再交错测试 6 种组合，每组独立启动进程 3 次。每轮保留 3 个连续约 2 秒窗口，4 次绘制，热状态均为 normal。表中为中位数。最后一个窗口的进程内存取自 iOS 的 `phys_footprint`，与 Android PSS 口径不同。

| 纹理数 | 编码 → GPU 格式 | 纹理 MiB | 进程内存 MiB | 引擎启动 ms | KTX2 准备总计 ms | 提交 FPS |
|---:|---|---:|---:|---:|---:|---:|
| 2 | PNG → RGBA8 | 3.583 | 131.9 | 219 | — | 59.81 |
| 2 | ETC1S → ETC2 RGB | 0.448 | 127.2 | 193 | 14.6 | 59.85 |
| 2 | UASTC → ASTC 4×4 | 0.896 | 128.0 | 206 | 17.5 | 59.73 |
| 24 | PNG → RGBA8 | 43.000 | 203.4 | 757 | — | 59.92 |
| 24 | ETC1S → ETC2 RGB | 5.376 | 138.7 | 368 | 31.7 | 60.09 |
| 24 | UASTC → ASTC 4×4 | 10.752 | 149.2 | 411 | 65.2 | 60.09 |

两种编码相对同机 PNG 的整帧平均绝对误差分别为 0.727 和 0.125，SSIM 为 0.996869 和 0.998921。启动组 54 个采样窗口内有 1 次间隔超过 33.33 ms，最长 39.54 ms。提交速率受窗口边界和在途帧影响，不能按面板实际刷新率解读。

| 运行中加载 22 张 | 同帧最长间隔 | 每帧 1 张最长间隔 | 分帧加载窗口超过 33.33 ms 次数 |
|---|---:|---:|---:|
| PNG | 931.46 ms | 85.37 ms | 22 |
| ETC1S | 536.94 ms | 70.75 ms | 1 |
| UASTC | 602.22 ms | 79.70 ms | 1 |

每种调度各测 1 次，前后纹理字节与对应 2 张、24 张启动组一致。即使分帧，仍会发生长帧。优先在过场前预热，不能承诺每帧一张就能稳定 60 FPS。尚未把同步读取、转码和 GPU 等待逐段隔离。

- 8192² 超预算测试加载了绿色的 4096² mip。截断文件被拒绝，另一张 ASTC 仍正常。换回正常包后截图与同机 UASTC 基准逐像素相同。
- Xcode 的 `sendMemoryWarning` 返回 POSIX 错误 2。改用诊断包在自身进程内发布一次 `UIApplicationDidReceiveMemoryWarningNotification`，经 SDL 到达引擎。22 张闲置纹理从缓存移除，计量从 11,274,136 降到 939,768 字节，前后截图 RGB 最大差为 0。这里验证了通知到缓存回收的路径，未触发真实 OOM。
- 首次上机修复了 [UIKit 场景生命周期](P31_MOBILE.md#ios-窗口与场景生命周期) 的启动崩溃。早期 24 张 UASTC 测试还遇到一次 Metal GPU 挂起，发生在纹理准备完成后的环境贴图烘焙阶段。修复后若天空盒和 IBL 同时关闭，保留待更新标记，直到任一功能启用才烘焙。提交失败时不再标记烘焙成功。修复前后混合场景截图一致，重跑上述全部组合未再出现挂起。尚未确定启用烘焙时该次驱动错误的具体成因。
- Android 表格采集于此次按需烘焙改动之前，iPhone 表格为改动之后的结果。启动与整进程内存只在同一表内比较。两端纹理格式和有效字节可以直接核对。

## 复测

```sh
./build/bin/genesis_tests --all-backends --filter m21
python3.14 -B tools/compare_ktx2.py --backend metal
./build/bin/genesis_editor --assets assets --backend metal --workspace game --headless --scene assets/scenes/texture_lab.scene.json --export-package build/TextureLab.gpkg
python3.14 -B tools/genesis_pack.py validate build/TextureLab.gpkg
python3.14 -B tools/genesis_regression.py record assets/scenes/texture_lab.scene.json --assets assets --all-backends --out build/texture-source --warmup 30 --samples 90
python3.14 -B tools/genesis_regression.py record build/TextureLab.gpkg --all-backends --out build/texture-package --warmup 30 --samples 90
```

`compare_ktx2.py` 在每次运行的独立目录保留三张截图、差异热图和 `report.json`。对照实际纹理数据时读取 `saved_texture_bytes`，它是每轮纹理总量相对 PNG 的差值。不同机器的格式、画面和时序可能不同。已有基线的回归目录请用 `compare` 或另选新目录。

### 移动端对照包

以下命令生成 12 个独立包并将其中一个导出为诊断 APK，构建过程不会操作手机。

```sh
probes=$(python3.14 -B tools/compare_ktx2.py --emit-mobile --out build/mobile/texture-probes | tail -1)
python3.14 -B tools/genesis_cli.py export-mobile "$probes/ETC1SSpread.gpkg" \
  --platform android --quality scene --profile --app-id org.genesis.textureprobe \
  -o build/mobile/texture-check
```

文件名前缀为 `PNG`、`ETC1S` 或 `UASTC`。无后缀表示启动加载 2 张，`Batch` 表示启动加载 24 张，`Burst` 和 `Spread` 分别表示运行中同帧加载和分帧加载。对照包里三行都使用同一编码。需要并排看三种编码时，用前面的 `TextureLab.gpkg`。

按[移动端复测说明](P31_MOBILE.md#真机性能复测)用独立 ID 安装、启动。保持前台，启动后等至少 3 个完整的 `Genesis pacing` 窗口，按同一 PID 保存本次启动以来的日志。每次换用新的输出目录，避免混合不同进程的数据。

```sh
capture=$(mktemp -d)
pid=$(adb shell pidof org.genesis.textureprobe)
adb logcat -d -v epoch --pid="$pid" -s SDL/APP:I > "$capture/player.log"
adb shell dumpsys meminfo "$pid" > "$capture/meminfo.txt"
python3.14 -B tools/genesis_cli.py profile-mobile --log "$capture/player.log" -o "$capture/report.json"
```

查看[采集字段](P32_MOBILE_PERFORMANCE.md#采集与分析)。如日志已轮转导致启动记录缺失，重新启动并尽早采集。运行中测试应对比包含第 150 帧的窗口与前后窗口的缓存字节、`max_ms` 和 `over33`，同时核对分辨率和绘制次数。
