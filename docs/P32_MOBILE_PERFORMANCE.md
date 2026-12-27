# P3-2 移动端持续性能与热管理

目标是减少预算检查和后台空转开销，并区分 GPU 超时、系统热压力、缓存增长和切后台造成的帧间隔。基线为 P3-1 `cb7572c`。已完成 Redmi 前台持续运行和恢复测试；未在相同条件下测量旧版，不能用 [P3-1 的短测数据](P31_MOBILE.md#上传路径与证据边界) 推算提升幅度。

## 运行时变化

- **纹理预算**：`TextureCache::gpuBytes()` 从每帧遍历所有缓存项改为读取累计值。加载、替换、虚拟纹理、默认立方体、路径失效、LRU 淘汰和清空时更新。仍按原口径估算字节数，不代表驱动分配总量；超预算时仍需筛选回收对象。
- **内存警告**：`SDL_APP_LOWMEMORY` 沿用 CPU 资源缓存清理，并回收未播放且无外部引用的音频缓存，以及至少 120 帧未使用、未被固定的 GPU 纹理。纹理走延迟释放，`Genesis pressure` 的 `gpu_retired_bytes` 表示移出缓存的估算量，不保证进程 PSS 立即下降。
- **后台**：不再推进引擎模拟之外的内置游戏回调，停止动态分辨率采样和帧统计，后台循环的等待由 16 ms 增至 64 ms。恢复时重置统计窗口；系统仍可能暂停线程或回收整个进程。
- **热状态**：前台最多每 5 秒查询一次 Android 29+ `PowerManager` 或 iOS `NSProcessInfo`。仅 `adaptive` 且沿用 Player 分辨率的标准管线受限。严重时每边上限为 75%，危急时为 50%，不会低于场景下限。连续 6 次较低等级后放宽上限，实际回升仍由 GPU 预算决定。不会改写场景设置、HUD、触控、自定义管线或其他画质档位。
- **无信号**：未知状态不触发降档，连续丢失有效信号 30 秒后解除热上限。Android API 28、缺失服务和越界返回值均视为未知。Redmi Note 9 Pro 的 `dumpsys thermalservice` 曾返回 `-2147483648`；不能据此断言过热或温度正常。电池温度不参与渲染控制。

## 生成诊断包

按 [P3-1 工具链说明](P31_MOBILE.md#准备工具链) 配置环境。诊断使用不同于现有赛车和切水果的 ID，构建命令不安装、不启动应用。

```sh
python3 -B tools/genesis_cli.py export-mobile games/ion_overpass \
  --platform android --app-id org.genesis.ioncheck --app-name 'Ion P32' \
  --quality adaptive --profile -o build/mobile/p32-android
python3 -B tools/genesis_cli.py export-mobile games/ion_overpass \
  --platform ios-simulator --app-id org.genesis.ioncheck \
  --quality adaptive --profile -o build/mobile/p32-sim
```

Game Center 也可勾选性能记录。第一次安装前核对设备和应用 ID，若同 ID 已有其他应用则换 ID。安装和覆盖都需要单独确认；覆盖时必须使用之前的签名。iOS 真机请使用团队拥有的 ID、开发签名和描述文件。模拟器不用于热管理或续航结论。

## 采集与分析

在 Android 设备上手动启动诊断游戏，进入测试场景；保持前台。下面的命令只读，默认从 PATH 或 Android SDK 查找 adb。多设备追加 `--device <serial>`。

```sh
python3 -B tools/genesis_cli.py profile-mobile --app-id org.genesis.ioncheck \
  --seconds 900 -o build/mobile/ion-15min.json
```

只读取指定 PID 从采集开始起的 SDL 日志，每约 30 秒采集一次系统指标。Android 以设备时钟和 `logcat -v epoch` 限定 `--seconds`，只统计完整落在区间内的帧窗口。收尾时读取系统指标和检查 PID 仍需时间，但不会延长帧统计区间。`events[].elapsed_s` 是相对设备起点的日志时间，`measurements[].elapsed_s` 是主机开始读取该组系统指标的时间，二者不能逐帧对齐。PID 变化、日志流退出、没有完整窗口或输出文件已存在会报错。每次测试换新文件名。已有 iOS 或 Android 控制台日志可离线解析，输入应仅含一个进程的一次运行：

```sh
python3 -B tools/genesis_cli.py profile-mobile --log ios-player.log -o ios-run.json
```

报告包含 `summary`、`measurements` 和 `events`。默认未启用 `--profile` 的包不记录帧窗口。

- `Genesis startup` 在启动 tick 后记录 SDL main 以来的 `boot_ms`、硬件格式能力和纹理缓存总量。`Genesis texture` 记录此时缓存中普通贴图的实际格式、尺寸、级数与有效字节，按格式汇总到 `summary.texture_bytes_by_format`。总缓存还可包括默认图、虚拟页等。运行中加载的贴图不会补写到启动清单。
- iOS 的 `Genesis memory` 每个完整帧统计窗口查询一次当前进程的 `TASK_VM_INFO.phys_footprint`。查看 `summary.ios_footprint_bytes` 中的采样数、最后一次值与采样最大值。接口不可用时省略。它和 Android PSS 的共享内存等计量规则不同，只适合在同一设备、同一采样时机对比。两者都不能捕获采样间隙的瞬时峰值。
- `Genesis ktx2` 在每次准备 KTX2 后记录耗时、成功状态、所选起始 mip 和目标字节数。`summary.ktx2` 累计捕获时段内准备次数、失败次数、准备阶段降级次数和 CPU 时间。GPU 分配重试、磁盘读取和上传时间不计入其中。查看首次加载需保留从启动开始的日志并用 `--log` 解析，实时的 `--app-id` 模式只收集开始采样后的新事件。详见[移动端对照包](M21_COMPRESSED_TEXTURES.md#移动端对照包)。
- `Genesis pacing` 按相邻两次成功提交完成的时间差计数，约 2 秒或 512 个间隔输出一窗。保留前台卡顿，重置跨前后台的间隔。首尾未完成窗口不代表完整测试时间。`submit_fps` 为总间隔数除以覆盖秒数，不是合成器呈现帧率。`window_gaps` 表示同一前台期间检测到的不连续窗口数，非零时检查日志丢失。
- `p50_ms / p95_ms / p99_ms / max_ms` 为单窗指标，`worst_window_p95_ms` 是最差窗口的 P95，并非整场 P95。`over33 / over50` 统计严格超过 1000/30 ms、50 ms 的间隔，后者属于前者。`thermal / ceiling / scale` 是窗口末的系统状态、当前上限和实际比例。
- `Genesis profile` 是独立的单帧 CPU、上传、GPU 和尺寸采样。`gpu_ms=-1` 表示没有取得结果。`cpu_asset_bytes` 仅含解码纹理和模型，`gpu_texture_bytes` 仅含纹理缓存。`pss_kib` 是 Android 进程内存，不能与 GPU 缓存相加。若 ROM 不提供计数器则保留空值。
- `device_discharge_uah` 仅当至少两次采样、所有采样均未外接电源、剩余电荷有效且未增加时计算。单位为微安时，是整机电荷差，不是瓦数、应用功耗或能量。USB 充电时该字段留空；放电测试需在已授权的无线调试环境或用独立功耗仪进行。

## 自动验证记录（2026-12-19）

M4 Max 上执行 `SDL_AUDIODRIVER=dummy build/bin/genesis_tests --all-backends`：716 项中 694 通过、22 跳过、0 失败，38,857 次检查无失败，跨后端图像比对 MATCH。单独运行 P3-2 专项 11 项通过。Editor、Studio、游戏库、移动导出、性能采集共 5 组 CTest 均通过。

Ion 的 Android 和 iOS 模拟器诊断包、关闭诊断的 iOS ARM64 真机包构建成功，内嵌 `boot.gpkg` 三者逐字节相同，只有前两者包含 `Genesis pacing`。iOS 真机包仍需开发签名。

## Redmi Note 9 Pro 实测（2026-12-20）

Android 10、Vulkan、60 Hz、USB 供电。独立安装 `org.genesis.ioncheck`，使用 `adaptive` 和 `--profile`。设备时间 00:00:00–00:15:00，已过冷启动阶段。日志没有游戏阶段字段，只能确认前台持续运行，不能认定为连续驾驶。

- **持续性**：448 个完整窗口覆盖 899.149 秒、53,613 个提交间隔，无缺窗、进程重启或后台恢复。平均 59.63 FPS；按窗口结束时间归入三个 5 分钟段，分别为 59.40、59.75、59.73 FPS。最差窗口 P95 为 21.34 ms，最长间隔 41.29 ms；2 个超过 33.33 ms，0 个超过 50 ms。
- **画质和呈现**：437 次独立采样均为 1220×550 场景、2168×978 输出，比例 56.25%。GPU、CPU 渲染、上传采样中位数分别为 15.42、2.46、0.16 ms。开始附近和第 5、10、15 分钟的 SurfaceFlinger 约 2 秒窗口分别为 59.38、59.84、59.85、59.37 FPS，不是整场呈现统计。
- **内存和热状态**：31 组系统采样中，PSS 从 392,417 到 391,067 KiB，峰值 393,006 KiB，未观察到持续增长。纹理缓存估计值保持 14,855,104 字节。电池温度从 15.7°C 升至 23.4°C。应用侧 PowerManager 始终返回 `normal`，`dumpsys thermalservice` 无有效等级。未触发热降档或内存警告；未测得脱离电源的放电量。
- **恢复**：长测后返回桌面 62.94 秒，原 PID 5634 热恢复。首个窗口 57.81 FPS，最长间隔 35.03 ms，未将后台时间计入；第二窗 59.86 FPS，合成器短测 59.86 FPS。恢复后输出变为物理分辨率 2400×1080，场景稳定在 1200×540（50%）。两次输出尺寸不同，应另行复核冷启动窗口、HUD 和触控，不将恢复数据混入前台对比。

**计时校正**：初版采集器请求 8 秒却统计了 14.085 秒，原因是结束阶段读取系统信息时日志仍在写入。修复后同设备 8 秒内纳入 3 个完整窗口（6.039 秒），7 项采集器测试通过。长测在修复前启动，本地 `build/mobile/p32-redmi-15min.json` 保留原始范围（901.172 秒，59.62 FPS）和系统测量；上面的帧数据以同一 PID 的带时间戳日志独立限定 900 秒后计算。

## 人工验收

1. 固定亮度、刷新率、画质、场景、供电与起始温度。对同一游戏分别记录冷启动、驾驶 5/10/15 分钟、暂停及前后台恢复。对比 `cb7572c` 时，两版均使用相同外部呈现和系统测量方法，旧版不支持新帧窗口。不要将 `scene` 与 `adaptive` 的结果解释为整版优化收益。
2. 核对是否发生进程重启、持续 PSS 增长、缺图、静音、输入卡住或恢复后时间跳变。返回前台后不能出现包含后台停留时间的慢帧。对照 [SurfaceFlinger 测量方法](P31_MOBILE.md#真机性能复测) 判断提交与呈现的差异。
3. 有热状态信号时观察 `thermal`、`ceiling`、`scale`。固定分辨率场景和 HUD 不应跟随热状态缩放。无有效信号时记录为未验证，不强制升温。收到真实内存警告时核对 `Genesis pressure`、可见纹理与播放中音频。
4. 分别运行 `build/bin/genesis_tests --filter p32_mobile --all-backends` 和 `python3 -B tools/test_mobile_profile.py -v`。前者覆盖热策略、间隔窗口、像素尺寸和缓存计数；后者使用样本及模拟进程验证采集器，不能代替连接真机跑完整流程。
