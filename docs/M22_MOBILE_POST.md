# M2-2 移动渲染路径与后处理开销

在 [Camera Lab](../assets/scenes/camera_lab.scene.json) 打开 **Pipeline → Visual graph**。默认勾选 **Fuse output**，允许最后的 HDR Composite 或线性 FXAA 在同一次绘制中完成显示编码。场景、材质、Lua 和包格式保持兼容，桌面、Android、iOS 和 Web 共用执行器。场景文件可用 `render.fuse_output = false` 保留独立输出，省略时默认允许融合。这个开关仅控制输出融合，纹理的按需分配和复用始终生效。

## 人工验收

在仓库根目录运行以下命令。

```sh
cmake --build build --target GenesisEditor GenesisPlayer GenesisTests -j 8
./build/bin/genesis_editor --assets assets --backend metal --workspace pipeline --scene assets/scenes/camera_lab.scene.json
```

1. 初次打开通常勾选了 **Thumbnails**。即使已勾选 **Fuse output**，提示仍会说明预览期间分开输出。先关闭 **Pass inspector** 和 **Thumbnails**，退出 **Solo**，保持场景缩放为 1。开关旁应显示 **Fused with FXAA**。
2. 切换 **Fuse output**。Camera Lab 的主相机后处理绘制从 6 次降为 5 次。切换前后到 **Game** 看斜灯、圆环、倒影和暗部。构图、方向和明暗应一致。保留同一视口尺寸，等下一帧读数刷新。
3. 关闭 FXAA 和 Color LUT 两个节点的 Enabled，使 HDR Composite 直连显示输出。开启融合后应显示 **Fused with HDR Composite**。重新打开缩略图或进入 Pass inspector，可分别看到合成和最终输出。将 Scene scale 降到 0.75 时应提示单独缩放，HUD 仍使用输出尺寸。
4. 切换 Render path 到 **FrameGraph**，关闭和打开 AO、Bloom。两者强度为正时，观察 **Graph targets** 从 0 到 2 再到 3。单独切换 AO 和 Bloom 也应看到相同数量。此模式本来就直接合成到输出。

如需准确对比运行时开销，请用下面的独立 Player。Editor 在采集缩略图时可能还会多一次向窗口的拷贝。

## 执行规则

- **截图和历史**。常规窗口直接使用交换链。无窗口、截图或需要读取窗口颜色的检查器才申请全分辨率 RGBA8 目标。恢复常规呈现或更改尺寸时释放。关闭 TAA 后释放两张历史纹理，启用期间切镜头仅重置历史有效性。
- **AO 和 Bloom**。每条链先写入自己的半分辨率纹理，再横向模糊到共享临时纹理，最后纵向模糊写回本链。FrameGraph 按每次读取时的生产者建立依赖。同一绘制不会同时读写同一纹理。标准 FrameGraph 跳过强度不大于零的整条链。Visual graph 根据编译后的活跃节点分配，保留独立分支的结果，只有生命周期不重叠且尺寸相同的池槽可以复用。GPU 资源按在途帧延迟销毁。
- **输出融合**。最后一个颜色输出必须只由 Viewport Output 读取，场景和输出尺寸相同，且末端为 HDR Composite 或线性 LDR 输入的 FXAA。执行一次 Gamma 或分段 sRGB 编码和方向转换，之后叠加 HUD。图的节点和连线保持原样。缩放、Solo、附件预览、保留节点纹理、其他末端或不兼容颜色空间会保留独立输出。原路径在显示编码前还有一次半浮点写入和双线性采样，融合后允许存在少量色阶差异。像素级复现旧图时关闭开关。
- **读数**。`Post draws` 计入后处理及拷贝的全屏四边形，含半分辨率绘制、TAA 和大气合成，不含天空盒、检查器缩略图、UI 或外部渲染器内部工作。`Color writes` 按每次绘制的整张颜色附件尺寸及格式估算，局部视口可能高估。`Graph targets` 仅含 AO、Bloom 和图的临时纹理池，不含相机、历史、深度、截图和预览。这里的字节数不包含读采样、对齐、压缩、缓存、瓦片驻留和待销毁对象，不能当作硬件带宽或进程峰值显存。

## 可复现实验

```sh
./build/bin/genesis_tests --all-backends --filter m22
python3.14 -B tools/compare_post.py --all-backends --out build/post-comparison
python3.14 -B tools/compare_post.py --emit-mobile --out build/post-mobile
```

[对照工具](../tools/compare_post.py) 复用 [Player 回归流程](P61_REGRESSION.md)。需要 NumPy 和 Pillow，可用 `--backend metal` 单测。输出目录包含场景、逐帧 JSON、截图、误差图及 report.json。两组分别切换双效果合成和 Camera Lab 的末端 FXAA。两种模式共享纹理复用，因此只反映融合开关的差异。工具核对实际路径、三角形、目标数、绘制次数、非黑屏、平均误差、最大误差和 SSIM。时间保留实测值，不以单次微小波动判失败。

在 Apple M4 Max 上以 Release、1280 × 720、预热 30 帧和采样 90 帧运行。下表每列使用同一组输入，旧版取本项改动前的本地 Player。字节按 RGBA16F 中间目标和 RGBA8 输出计算，1 MiB 为 1,048,576 字节。

| 场景和路径 | 旧版目标大小 | 新版目标大小 | 后处理绘制 | 每帧颜色写入估算 |
|---|---:|---:|---:|---:|
| 标准 FrameGraph，AO 和 Bloom | 8.79 MiB | 5.27 MiB | 7 → 7 | 14.06 → 14.06 MiB |
| Visual graph，AO 和 Bloom → HDR Composite | 15.82 MiB | 5.27 MiB | 8 → 7 | 21.09 → 14.06 MiB |
| Camera Lab，末端 FXAA | 14.06 MiB | 14.06 MiB | 6 → 5 | 38.67 → 31.64 MiB |

双效果图在新版关闭融合时占 12.30 MiB，开启后再省 7.03 MiB。Camera Lab 已复用两个全尺寸池槽，减少一次绘制后峰值槽数仍为两个。截图目标单独统计，1280 × 720 常规呈现还可省 3.52 MiB，无窗口对照进程需要保留这张纹理。

- **桌面**。OpenGL、Vulkan、Metal 和 WebGPU 的双效果和 Camera Lab 对照均通过。相对旧版，标准 FrameGraph 截图逐像素一致，双效果和 Camera Lab 的 RGB 最大绝对差分别为 1 和 3，范围为 0 到 255。两组均少写 7,372,800 字节每帧。WebGPU 的 Camera Lab 有效 GPU 时间戳不足，未据此计算速度提升。
- **浏览器**。Chrome WebGPU 实际加载四个完整包，960 × 540，预热 30 帧并记录 90 帧。核对纹理创建、画面方向和非黑屏。合成链开启融合后只创建三张 480 × 270 的后处理目标，无全尺寸 RGBA8 截图目标。浏览器帧间隔受刷新率限制。
- **移动端**。Android arm64 和 iOS arm64 均已构建 Release 及带采样的诊断版本，核对了内置包。此次没有可用的 USB 手机，尚无本项真机帧耗时、功耗或硬件带宽结论。

### GPU 计时与回归

下表取同一后端整个计时区间的中位数，单位为毫秒。每格左边是改动前的 Player，右边是最终版，使用相同的场景文件。三个场景在四后端均通过画面和性能回归阈值。不同后端的计时范围有差别。

| 桌面后端 | 双效果 Visual graph | 标准 FrameGraph | Camera Lab |
|---|---:|---:|---:|
| OpenGL | 1.419 → 1.142 | 1.088 → 1.004 | 1.231 → 1.099 |
| Vulkan | 0.309 → 0.294 | 0.277 → 0.282 | 0.533 → 0.520 |
| Metal | 0.310 → 0.283 | 0.289 → 0.291 | 0.719 → 0.709 |
| WebGPU | 0.250 → 0.234 | 0.231 → 0.232 | 有效样本不足 |

标准 FrameGraph 主要减少常驻纹理，绘制次数相同，部分后端的计时略有增加。单独在新版本切换融合开关时，OpenGL 两组的中位数分别为 1.153 → 1.172 和 1.171 → 1.205 毫秒，另一次采样方向相反。可以稳定复现的是减少一次绘制和对应的颜色写入量，具体速度收益因设备和场景而异。

四后端全量测试共 827 项，其中 805 项通过，22 项按能力或适用后端跳过，0 项失败。M2-2 专项 12 项全部通过，覆盖奇数尺寸、截图、回收、TAA 重启、Gamma 与 sRGB、缩放回退、HUD、预览、Solo 和并行分支。

## 手机复测

`--emit-mobile` 输出 `composite-separate.gpkg`、`composite-fused.gpkg`、`fxaa-separate.gpkg` 和 `fxaa-fused.gpkg`。用同一手机和相同分辨率分别导出并测量，保持温度、刷新率、场景和采样窗口一致。按 [移动端性能采集](P32_MOBILE_PERFORMANCE.md) 开启 `--profile`，不要将诊断日志开销计入发布版基准。

```sh
python3 -B tools/genesis_cli.py profile-mobile --app-id org.genesis.postlab --seconds 60 -o build/post-android.json
python3 -B tools/genesis_cli.py profile-mobile --log ios-player.log -o build/post-ios.json
```

逐帧 Player JSON 和手机的 `Genesis profile` 样本包含 `post_draws`、`post_targets`、`post_target_bytes`、`post_write_bytes`、`capture_bytes`、`post_output`。手机报告的 `summary.post` 给出采样最大值及实际路径。常规呈现时 `capture_bytes` 应为 0。检查 `post_output` 为 `composite` 或 `fxaa` 后再比较融合收益。若为 `resample`，先检查实际的 scene 与 output 尺寸。
