# M2-4 设备能力与移动画质分级

同一个场景可以随 Player 发布设置选择效果预算，也可以为特定关卡单独指定。**默认保留原画质**。已有的分辨率策略、热管理、图形管线预热和着色器变体裁剪各自继续生效。档位只限制已经启用的效果，不会改变窗口、触控、HUD、材质、贴图或模型，也不会替场景开启新效果。

## 在 Editor 验收

从仓库根目录运行下列命令。脚本复用 Camera Lab 的几何、相机、光照和调色，增加四级联方向光阴影、体积雾和 DDGI。原场景保持不变。Python 需安装 NumPy 和 Pillow。

```sh
cmake --build build --target GenesisPlayer GenesisEditor GenesisTests -j 8
cases=$(python3.14 -B tools/compare_quality.py --emit-mobile | tail -1)
./build/bin/genesis_editor --assets assets --backend metal --workspace pipeline \
  --scene "$cases/auto/quality.scene.json"
```

1. 打开 **Pipeline → Effect quality**。将 **Scene tier** 从 **Auto on device** 改为 **Low**。**Active tier** 表示当前设备选用的档位。**Limit** 是档位上限，**Last frame** 显示上一帧提交的参数或探针更新数。悬停在各行名称上可查看说明。没有执行该效果或等待新帧时显示短横线。
2. 观察阴影图边长变为 512、级联变为 1、SSR 步数变为 32、体积步数变为 8。探针位置和数量不变。静态场景中 108 个探针更新完后会停止，已收敛时切档不会强制重算。用 **Game** 看球体底座阴影与地面细线倒影，或用 **Pass inspector** 对照 Directional Shadow 附件尺寸。
3. 依次切到 **Medium**、**High**、**Scene (original)**。本示例的原始参数刚好等于高档上限。回到原档后，图节点和场景的原始设置应保持不变。降低节点自己的反射步数后，即使选高档也不会把它调高。关闭缩略图和 Pass 检查器可检查 [FXAA 输出融合](M22_MOBILE_POST.md)。
4. 修改下拉菜单会标记场景已更改。另存或导出后重新打开，确认保留的是档位选择。选择 **Inherit Player** 后保存，场景省略 `render.quality_tier`，发布时可在 **Game Center** 的移动导出面板选 **Effect tier**。显式 **Scene (original)** 会保留原始参数，即使发布时选了低档。新建场景恢复继承。

## 预算与判档

| 档位 | 阴影图边长 | 阴影级联 | SSR 步数 | 体积步数 | 每帧 DDGI 探针更新 |
|---|---:|---:|---:|---:|---:|
| Low | 512 | 1 | 32 | 8 | 4 |
| Medium | 1024 | 2 | 64 | 16 | 12 |
| High | 2048 | 4 | 96 | 32 | 24 |
| Scene | 原值 | 原值 | 原值 | 原值 | 原值 |

[判档逻辑](../src/genesis/renderer/effect_quality.hpp) 使用初始化时取得的系统物理内存和 RHI 报告的最大二维纹理边长、计算着色器支持情况。系统内存与可用显存、可用进程内存是不同指标。自动档的阈值是第一版保守估计，不能保证特定帧率。规则按顺序匹配。

- 最大纹理边长已知且不超过 4096，或已知系统内存不超过 4096 MiB，选 Low。
- 剩余设备中，内存或纹理上限未知时选 Medium。Web 不使用 WebAssembly 堆大小推算物理内存。
- 内存至少 7680 MiB、纹理边长上限至少 16384 且当前后端支持计算着色器，选 High。其余选 Medium。后端暴露的能力可能不同，同一台机器切换后端后也可能选到不同档位。对照后端画面时应指定相同的固定档。
- Android 和 iOS 的 Auto 以容量判档为上限。标准管线初判为 Medium 或 High 时，启动阶段逐帧复用 Profiler 的异步 GPU 时间戳，最多尝试 24 帧、接受 8 个有效样本。连续 3 次超过约 133.3 ms 时降到 Low，High 连续 4 次超过约 66.7 ms 时可降到 Medium。首次降档后停止校准，重载场景或切出再进入 Auto 才重测。校准窗口只覆盖开场负载。没有计时支持时保留容量判档。
- 固定档不参与校准。分辨率和热上限仍由[分辨率策略](P31_MOBILE.md#画质与场景优先级)控制。固定全分辨率的 Auto 可以降低效果预算，仍维持全分辨率。旧场景未指定效果档时，默认 Player 采用 Scene。可选的场景字段接受 `scene`、`auto`、`low`、`medium`、`high`。旧版或无法识别的字段值回到继承。

方向光级联在图节点覆盖后取上限。阴影图还受硬件最大边长限制。更换尺寸时一起更新阴影图和描述符，在原有帧资源回收点释放旧绑定，切换期间可能短暂同时持有两份资源。稳定档位继续使用原纹理。SSR 行表示本帧各反射 Pass 中最大的步数上限，实际命中可提前退出。体积行表示传入 Shader 的步数参数，雾区每段使用一半、至少 4 步。降低探针预算会延长间接光收敛时间。自定义脚本的独立绘制和独立渲染目标不受这五项预算控制。

### 移动端低档与环境烘焙

移动 Low 保留效果开关和图连接。在标准 PBR 网格和对应的实例化路径，阴影 PCF 从 16 个采样点减到 4 个。高级材质、材质图、虚拟纹理和 Meshlet 沿用自己的着色器。景深从 16 点减到 8 点。DDGI 仍更新同样的空间探针，以四面体插值读取 4 个邻居。没有穿过云层的光线改用指数高度雾积分，省略风噪声。阴影和离焦边缘可能更粗，雾的细节也会减少。显式开启预热时，可能降档的 Auto 会预热两条路径，共用原有的 32 条管线上限。

移动端所有效果档都复用[环境光烘焙](../src/genesis/renderer/render_system_ibl.cpp)的纹理尺寸、格式和 mip 链。漫反射改用 512 个余弦加权方向，按每个方向覆盖的立体角选择源 mip。镜面第 0 层合并重复方向，其余层保留原采样预算。按完整面分批提交，单个面仍可能超过分批预算。由于积分方法改变，移动 Scene 可能与旧版本有轻微像素差异。桌面和 Web 延续原来的积分路径。

## 独立 Player 与移动发布

以下两条命令复用上面的 `cases`。移动端的 `--quality` 仍管理分辨率。该对照场景显式固定 1 倍缩放，方便单独测量效果成本。

```sh
./build/bin/genesis_player --assets assets --backend metal --tier low \
  --scene "$cases/inherit/quality.scene.json"
python3.14 -B tools/genesis_cli.py export-mobile "$cases/inherit.gpkg" \
  --platform android --tier auto --quality adaptive --app-id org.genesis.qualitylab.m24 \
  --profile -o build/mobile/quality-android
```

`--tier` 设置 Player 缺省档位，移动构建对应 `GENESIS_MOBILE_TIER`。桌面 IPC 的 `open.params.tier` 可覆盖进程缺省，场景显式值优先。原生移动诊断包在 `Genesis startup` 记录请求、判档依据、首帧参数，在 `Genesis pacing` 记录最新帧。桌面 Player 的 `inspect`、`profile` 和 Web 的 `inspection` 都返回 `quality`。其中 `scene` 表示场景选择，`requested` 是继承解析后的请求，`effective` 是设备实际档位，`reason` 表示选择原因。检查 GPU 时间时以对应设备的有效时间戳为准。

## 自动复测

```sh
./build/bin/genesis_tests --all-backends --filter m24
python3.14 -B tools/test_mobile_export.py
python3.14 -B tools/test_mobile_profile.py
python3.14 -B tools/compare_quality.py --all-backends
```

[自动对照](../tools/compare_quality.py) 为每个后端和档位启动独立 Player，在 1280×720 下以 1/60 秒固定步长运行。先运行 32 帧让最低档的探针完成更新，再测 60 帧。脚本输出每帧数据、PNG、差异热图和 `report.json`。同一后端下以继承默认值为基准，检查原档和本示例高档像素相同，中低档产生可见差异，所有档保留 FXAA 融合、分辨率和非空画面。[切档回归](../tests/test_m24_quality.cpp) 还会在同一进程往返切换，锁定风速以消除移动雾噪声，并检查实际阴影纹理和预热复用。

## 本机对照结果

Apple M4 Max，64 GiB，Release。六组场景在桌面四后端每轮共 24 次独立运行，两轮均通过。下表为第一轮 GPU 毫秒中位数和绘制次数，各后端计时范围不同，仅在同一行比较。原档列取未设置场景和 Player 档位的运行。

| 后端 | 原档 | Medium | Low | 绘制次数（原档 / 中 / 低） | Auto |
|---|---:|---:|---:|---:|---|
| OpenGL | 2.540 | 1.904 | 1.617 | 68 / 45 / 32 | Medium |
| Vulkan / MoltenVK | 1.226 | 0.940 | 0.760 | 71 / 45 / 32 | High |
| Metal | 2.032 | 1.526 | 1.129 | 71 / 45 / 32 | High |
| 原生 WebGPU | 样本不足 | 样本不足 | 样本不足 | 71 / 45 / 32 | High |

- 各后端原档与显式 Scene、本例 High 逐像素相同。Auto 与对应的手动档逐像素相同。四后端中档相对原档的 SSIM 约 0.9947，低档约 0.9845。以任一 RGB 通道差值大于 8 统计，约 1.04% 和 2.22% 的像素发生变化。静态截图无法说明运动中阴影的稳定性。
- Metal 中档和低档的 GPU 耗时中位数分别下降约 25% 和 44%。第二轮 Metal 的原档、中档、低档分别为 2.073、1.526、1.158 ms。第一轮 Vulkan 低档的 P95 为 1.746 ms，原档为 1.720 ms。中位数下降不能保证每帧都更快。原生 WebGPU 在原档、中档、低档分别取得 17、20、28 个有效时间戳，均低于 60 帧中至少 48 帧的报告门槛。
- Chrome WebGPU 实跑继承、低、中、高和自动档。自动档因系统内存未知回退到中档，画面和手动中档一致。浏览器和桌面 WebGPU 读取设备信息的环境不同。
- iOS 模拟器在同一份继承场景包上切换两个 Player 构建。Low 和 Auto 均为 2556×1179，首帧分别更新 4 和 24 个探针，预热后首帧均未新增管线。Auto 读到宿主机的 64 GiB 内存并选 High。

## 修复后的真机验收

使用与基线相同的 Camera Lab 压力场景、原生输出和诊断 Player。固定档保留 1 倍缩放。只有最后一列移除了场景的 `render_scale` 和 `dynamic_resolution`，由 Player 的 Adaptive 策略管理内部尺寸。下表为每次独立运行的总提交间隔数除以总采样时长，包含校准和探针更新，不含启动预热。固定档每次约 12–20 秒，Adaptive 约 24–29 秒。数值为提交帧/秒。

| 设备 | Scene 原档 | 手动 Medium | 手动 Low 首测 | Auto 固定分辨率 | Auto + Adaptive |
|---|---:|---:|---:|---:|---:|
| Redmi Note 9 Pro，Vulkan，2400×1080 | 1.04 | 1.51 | 3.63 | 3.24 | 9.67 |
| iPhone 14，Metal，2532×1170 | 18.51 | 28.68 | 59.46 | 31.21 | 56.47 |

- **Redmi** 在第 6 帧的首个采样窗口已从 Medium 降到 Low。固定分辨率时保持 2400×1080，开启 Adaptive 时降至 1200×540，最后 3 个窗口为 10.47 提交帧/秒，GPU 计时样本末三次中位数约 95 ms。修复前 Adaptive 始终停在 1 倍，只有 1.51 提交帧/秒。即使现在到达缩放下限，该场景仍达不到 30 帧/秒。半分辨率下倒影边缘有明显锯齿。
- **iPhone** 的 8 次独立启动均完成，包含 3 次低档和此前出现 GPU 错误的关闭体积雾与 DDGI 对照。3 次低档分别为 59.46、58.31、48.67 提交帧/秒，最后一次热状态为 `warm`，后两次各测约 4 秒。Auto 保留 Medium，Adaptive 最终为 1583×731，末 3 个窗口为 59.98 提交帧/秒。未复现 GPU 挂起，仍需长时运行与更多机型验证。
- **画面对照** 在固定原生分辨率下，Redmi 自动档与手动低档、iPhone 自动档与手动中档的截图 RGB 分别完全一致。移动 Scene 与旧版本相比，任一 RGB 通道差值超过 8 的像素占比分别为 0.00019% 和 0.00034%。桌面四后端的 24 组截图各自与修复前逐像素一致。Chrome WebGPU 实跑 5 档均通过。
- **成本与诊断** 本场景开启预热后，可能切档的 Auto 预热 20 条管线，手动档 16 条，均未出现预热失败或首帧新建管线。Redmi 固定分辨率 Auto 的预热时间从约 1.85 秒增至 2.47 秒。运行中从 `Genesis pacing` 或 [mobile_profile](../tools/mobile_profile.py) 的 `last_quality` 查看最终档位、`tier_reason`、`compact` 和缩放，`startup` 只反映首帧。Redmi 自动档 PSS 从 520.0 增至 521.1 MiB，iPhone 对应物理占用从 216.9 降至 215.7 MiB，两种指标不可直接比较。

## 修复前的真机基线

下表记录修复前开启诊断的 Player。Camera Lab 压力场景显式固定原生分辨率，保留阴影、SSR、体积雾、DDGI 和景深。每次成功运行取 6 个连续的 `Genesis pacing` 窗口，共约 12–17 秒。单位为提交帧/秒，按总提交间隔数除以总时长计算，包含探针更新期。结果只适用于该场景和设备。

| 设备与后端 | 分辨率 | Scene 原档 | Auto | Low |
|---|---:|---:|---:|---:|
| Redmi Note 9 Pro，Adreno 618，Vulkan | 2400×1080 | 1.03 | 1.51（Medium） | 1.97 |
| iPhone 14，A15，Metal | 2532×1170 | 15.73 | 18.12（Medium） | 两次均在首帧挂起 |

两台设备分别报告 5582 和 5709 MiB 系统内存，均按 `moderate_memory` 选中档。自动档首帧均为 1024 阴影图、2 级联、64 步反射、16 步体积雾、12 个探针，预热创建 16 条管线，失败 0 条，首帧新增 0 条。两端截图均能看到主体和地面倒影。Redmi 手动中档为 1.52 提交帧/秒，截图与自动档 RGB 逐像素相同。低档到第 28 帧才观测到探针更新停止。

### Android 持续过载

Redmi 自动档抽样的 GPU 耗时中位数为 672 ms，渲染线程 CPU 为 0.85 ms。保留中档分别关闭体积雾、DDGI、SSR、景深时，提交帧/秒分别为 2.42、2.02、1.64、1.58。四项同时关闭为 3.72。只把宽高减半为 5.05，减半并关闭这四项为 11.05。各对照仅测 4 个窗口，效果之间有交互，不能直接相加。

另测移除场景的 `render_scale` 和 `dynamic_resolution`，由 Player 启用 Adaptive。Redmi 仍为 1.51 提交帧/秒，6 个窗口一直保持 1 倍，采样日志为 `awaiting_gpu`。GPU 时间戳约 667 ms，超过旧版采样入口与分辨率控制器的 250 ms 过滤上限。现行处理见[持续过载策略](P18_RESOLUTION.md)。

### iOS 启动与分辨率对照

原版两次 Low 都在 HDR 加载后、环境光烘焙完成前报告 Metal `kIOGPUCommandBufferCallbackErrorHang`，随后设备丢失。[烘焙](../src/genesis/renderer/render_system_ibl.cpp)使用环境组件的尺寸，五项档位预算不改变它。尚不能归因于低档设置或某个特定着色器。

仅在临时诊断版中保持尺寸与采样数，将漫反射卷积和镜面预过滤分别拆为 6 和 4 次提交。Low 成功启动一次，测得 23.43 提交帧/秒。Scene、Auto 各自与原版截图 RGB 一致，手动中档与 Auto 也一致。另一轮关闭体积雾和 DDGI 的启动在漫反射卷积期间收到 `kIOGPUCommandBufferCallbackErrorInnocentVictim`，表示命令因 GPU 错误恢复而被丢弃。分批方案仍未证明能稳定启动。

该诊断版用中档和 Adaptive 运行约 24 秒，缩放降到 0.5（1266×585）后，最后 7 个窗口约 60 提交帧/秒，全程平均 48.61。这个结果包含降低内部分辨率的收益，不能作为原版全分辨率性能。

### 内存与热状态

原版自动档下，Redmi 的 PSS 从 527.7 增至 529.4 MiB，iPhone 的物理占用从 216.4 增至 216.5 MiB。两端短测均报告正常热状态。iOS 模拟器曾在第 2–12 秒出现低档 116→574 MiB、自动高档 114→592 MiB 的增长。iPhone 真机短测未见类似增长，档位和环境有差异，尚需长时复测内存和温控。
