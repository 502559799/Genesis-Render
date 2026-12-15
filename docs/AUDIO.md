# Genesis Render v8 — 引擎级音频子系统与音画同步粒子工作台（Audio Subsystem & Reactive Studio）

本文档介绍参考 Godot Engine（`master` 分支 `servers/audio/` 与 `scene/audio/`）设计并落地的引擎级音频子系统 `Genesis::Audio`（`src/genesis/audio/`）、ECS 音画同步体系以及配套的交互式测试场景 `Audio Reactive Studio`（`--scene audio`）。

---

## 1. 设计目标与 Godot `master` 架构对齐

| Godot `master` 核心概念 | Genesis Render 对应实现 | 核心职责与增强设计 |
|---|---|---|
| `AudioServer` | `Genesis::Audio::AudioServer` (`audio_server.hpp/.cpp`) | 全局混音与总线调度中心；支持 SDL2 实时音频回调线程 + 确定性锁步离线混音（`--headless` / `--fixed-dt` / `--record` 100% 驱动频谱与时钟） |
| `AudioBusLayout` | 多级有向无环图（DAG）总线 + JSON 布局文件 (`default_bus_layout.json`) | 支持任意总线增删、重命名、音量（dB）、Mute、**严格 DAW Solo 隔离**、BypassEffects、**深度拓扑排序级联 Send**、防环检测与**两阶段前向引用 JSON 序列化** |
| `AudioEffect` / `AudioEffectInstance` | `AudioEffect` + `AudioEffectInstance` (`audio_effect.hpp/.cpp`) | 完整实现 **17 种** 经过声学数学标定的立体声 DSP 效果器，支持动态插拔、上移/下移重排、单特效 Bypass 与反射参数描述 |
| `AudioStream` / `AudioStreamPlayback` | `AudioStreamWAV` / `AudioStreamMP3` / `AudioStreamGenerator` (`audio_stream.hpp/.cpp`) | 不可变共享音频流资产 + 每播放器独立 `double` 高精度游标实例；支持 8/16/24/32-bit PCM & Float WAV、`minimp3_ex` 零漂移无缝循环 MP3 解码、程序化合成器与 `(src_sr / dst_sr) * pitch_scale` 线性插值重采样 |
| `AudioStreamPlayer` / `2D` / `3D` | `AudioStreamPlayerComponent` / `2D` / `3D` (`audio_components.hpp`) | 覆盖全局非定位播放、2D 屏幕/世界坐标等功率声像定位、3D 空间化距离衰减（4 种模型）+ 指向性声锥 + 远距空气吸收低通 + 径向多普勒频移 |
| `AudioListener2D` / `AudioListener3D` | `AudioListener2DComponent` / `AudioListener3DComponent` | 绑定主相机或自定义实体的 2D/3D 听者姿态与逐帧速度追踪 |
| `AudioEffectSpectrumAnalyzer` | `SpectrumAnalyzerProcessor` (`audio_analysis.hpp/.cpp`) | 每条总线内置双声道正交功率谱 1024 点 FFT（`Z[n] = L[n] + i·R[n]`，反相立体声 `R = -L` 能量 100% 保留不抵消）、32 段对数频谱、SubBass/Bass/LowMid/Mid/HighMid/Treble 六频段能量包络与正向谱通量节拍检测（单调递增 `beat_sequence`） |
| *(Genesis 音画扩展)* | `AudioReactiveComponent` + `AudioSystem` (`order = 105`) | 在 `TransformSystem (100)` 之后、`ParticleSystem (130)` 之前同帧采样总线频段能量与节拍序号，零帧滞后调制 3D 粒子发射率、速度、尺寸、湍流、颜色与单拍单次 `burst()` |

---

## 2. 核心架构与工程保障细节

### 2.1 双模式驱动：实时 SDL2 硬件输出 + 确定性锁步离线混音
- **交互窗口模式**：通过 `SDL_OpenAudioDevice`（`AUDIO_F32SYS` 双声道交错浮点，`48000 Hz`）实时驱动声卡输出；主界面无阻塞读取原子峰值电平表（VU Peak / Hold / Clip）与最新 FFT 频谱快照。与引擎已有的 `MediaPlayer` 独立持有各自的 `SDL_AudioDeviceID`，严禁调用全局 `SDL_CloseAudio()`，多场景往返互不干扰。
- **确定性录制与无头测试模式**：当检测到 `--headless`、`--fixed-dt`、`--screenshot`、`--record` 或 `--selftest` 时，自动切换为确定性锁步模式（`stepDeterministic(dt)`），按精确帧率推进混音采样帧，确保无声卡服务器、自动化单元测试与离线逐帧视频录制均具备 100% 可复现的频谱响应与节拍序列。

- **播放器生命周期**：全局、2D 和 3D 播放器共用 `play([秒])`、`stop()`、`seek(秒)`。`autoplay` 只触发一次，持续循环由 `loop` 控制。SDL 回调可能在两次 ECS 更新之间回收已结束的声音；此时只有新的 `play()` 请求才会重播，旧的 `playing` 状态或一次 `seek()` 都不会启动新声音。播放中再次 `play()` 在原声部上定位，不叠加第二条声音。
- **宿主暂停**：`AudioServer::setSuspended(true)` 独立暂停混音。编辑器离开游戏试玩工作区时通过 `Engine::setSimulationSuspended(true)` 同步暂停游戏时钟和混音。任一暂停仍有效时，回调和离线混音均输出静音，保留播放位置、各声部的 `paused` 标记和总线设置；切回 `Game` 只解除工作区暂停，切换场景时由 `stopAll()` 释放旧场景声音。

### 2.2 多级总线 DAG 拓扑级联与严格 DAW Solo 隔离
- **任意多级拓扑路由**：每次混音按各总线到 `Master (0)` 的有向路径深度**从叶到根降序求值**（例如 `Pad -> SubMix -> Ambient -> Music -> Master` 任意级联均在同一音频块内无延迟逐级汇入），`setBusSend` 内置 `wouldCreateCycleLocked` 环路拦截。
- **严格 DAW Solo 语义**：当任意子总线开启 `Solo` 时，不仅未 Solo 的旁支总线静音，仅作为祖先通路存在的父总线（如 `Master`）也标记为仅转发 Solo 子信号——**直接挂载在非 Solo `Master` 上的播放器被严格门控静音**，只有当 `Master` 自身也开启 `Solo` 时才放行直连音源。
- **两阶段 JSON 布局加载与全局重命名同步**：`loadBusLayoutJson` 第一遍创建所有总线，第二遍绑定 `send` 目标名称，天然支持前向引用（如排在前面的 `Music` 发送到排在后面的 `SFX`）；总线重命名或删除时自动同步更新所有活跃混音 Voice 与 ECS 播放器/响应式组件的 `bus` 字段。

### 2.3 17 种数学标定立体声 DSP 效果器
每条总线可挂载任意数量的 DSP 效果链，所有效果器均完成声学增益与频率响应标定：
1. **`Amplify`**：精确 dB 线性增益（`-80..+24 dB`）。
2. **`LowPassFilter` / `HighPassFilter` / `BandPassFilter` / `NotchFilter`**：基于 Audio EQ Cookbook 的标准 RBJ 双二阶（Biquad）滤波器，通带严格 `0 dB` 单位增益，阻带深衰减。
3. **`EQ`（3 段） / `EQ6`（6 段：`32 / 100 / 320 / 1k / 3.2k / 10k Hz`）**：级联 Peaking EQ 双二阶滤波器，在各频段中心频率处精确匹配目标 dB 增益。
4. **`Compressor`**：支持阈值（Threshold）、压缩比（Ratio）、启动/释放时间（Attack/Release）与补偿增益（Makeup dB）的包络动态压缩器。
5. **`Limiter`**：`0 ms` 瞬时攻击砖墙限幅器（Brickwall Peak Limiter），保证任意强脉冲绝不越过设定 Ceiling（dB）上限。
6. **`Reverb`**：立体声 Freeverb（8 并行阻尼梳状滤波器 + 4 串联全通扩散器 + 预延迟缓冲）；`wet = 0` 时严格零延迟直通干声。
7. **`Delay`**：以 `AudioServer` 实际设备采样率为基准分配的双抽头立体声乒乓延迟与低通阻尼反馈。
8. **`Chorus`**：正交 LFO 调制的立体声多声部合唱效果器。
9. **`Distortion`**：支持 `SoftClip`、`HardClip`、`Tanh`、`Foldback`（波折）与 `Bitcrush`（降采样量化）5 种非线性失真模型。
10. **`PitchShift`**：双汉宁窗正交重叠相加（Dual-Window Overlap-Add Granular Pitch Shifter），支持 `-12..+12` 半音无变调速实时移调（`+12 st` 精确倍频，`-12 st` 精确半频）。
11. **`Panner`**：等功率立体声声像旋转。
12. **`StereoEnhance`**：Mid/Side 立体声宽度增强与 Haas 微延迟扩展。
13. **`SpectrumAnalyzer`**：可显式挂载或直接读取每条总线内置的双声道正交 FFT 分析器。

### 2.4 3D 空间声学与多普勒效应
- **对称点声源折算**：双声道音频流用于 `AudioStreamPlayer3D` 时先执行对称单声道能量折算 `0.5 * (L + R)`，再施加听者坐标系下的等功率方位角 Panning，保证单侧立体声素材在听者左右两侧等距位置呈现完全对称的双耳能量交换。
- **4 种距离衰减 + 指向性声锥 + 空气吸收**：支持 `InverseDistance`、`InverseSquareDistance`、`Logarithmic`、`Disabled` 四种模型，配合内外声锥角度衰减与远距离高频空气吸收一阶低通滤波。
- **径向多普勒频移**：实时计算声源与听者在连线方向上的相对径向速度 $v_r$，按经典声学公式缩放重采样步进（接近升调、远离降调，带安全钳位防奇异点）。

---

## 3. `Audio Reactive Studio` 场景与 DAW 交互工作台（`--scene audio`）

![Audio Studio Metal](images/audio_studio_mtl.png)

### 3.1 音画同步 3D 粒子舞台
- **32 根环形发光 3D 频谱柱 + 悬浮水晶峰值帽**：环绕深色金属反射舞台排列，实时映射 `Master`（或任意选定总线）的 32 段对数 FFT 能量与峰值保持高度。
- **中央 `SonicReactorCore` + 双正交霓虹陀螺环 + 地面节拍冲击波**：随低频包络呼吸缩放，每次节拍触发向外扩散的 `CommandBuffer` 3D 发光冲击环。
- **6 组 3D 柔光加法混合粒子系统**：
  1. `BassPlasmaFountain`（Bass 驱动中央垂直等离子喷泉 + 节拍爆发）
  2. `BeatShockwaveRing`（SubBass + Beat 驱动地面环形向外冲击粒子）
  3. `MidSwirlNebula`（Mid 频段驱动中空螺旋湍流星云）
  4. `TrebleStarlight`（Treble 高频驱动穹顶星芒飘落）
  5. `OrbitChime3D_A` / `OrbitBeacon3D_B`（两颗带 3D 指向性声锥可视化与多普勒频移的环绕点声源卫星及世界空间彗尾粒子）

| 纯享 3D 音画同步粒子舞台 (`--no-ui`) | Sub-Bass 重低音预设 (`Deep Bass Reactor`) |
|---|---|
| ![Stage Particles](images/audio_stage_particles.png) | ![Bass Groove](images/audio_studio_bass_groove.png) |

### 3.2 四大 Tab 交互式 DAW 面板
1. **`Transport & MP3`**：播放/暂停/停止/重头开始、进度条拖拽 Seek、音量/音高/声像/全局倍速调节、7 套内置音源切换（4 首内置无缝循环 MP3 + 1 个 WAV + 2 个实时合成器）、**外部 `.mp3/.wav` 路径加载、文件夹一键扫描列表与窗口文件拖拽（Drag & Drop）即放即播**。
2. **`Mixer & Buses`**：完整 DAW 多轨混音台通道条（双声道实时峰值表 + Clip 指示灯、dB 推子、`M` Mute、`S` Solo、`B` Bypass、防环 `Send` 下拉框、总线新建/重命名/删除、6 套一键混音与母带预设、JSON 总线布局保存/加载）。
3. **`DSP Effects`**：选定总线的 DSP 效果器机架，支持从 17 种效果器中任意添加、启用/旁路、上下调整串联顺序、删除及全部声学参数实时滑块调节，底部实时绘制该总线的 32 段 FFT 频谱柱与六频段能量条。
4. **`Spatial & Particles`**：3D 环绕声源半径/角速度/多普勒强度/衰减模型/声锥开关实时调节、2D 交互声像触控板（点击任意坐标触发对应 2D 空间方位的音效），以及 4 大音画同步粒子层的频段映射、增益、节拍爆发粒子数和一键手动触发节拍爆发验证。

---

## 4. 命令行运行与自动化验证

```bash
# 启动交互式音频与粒子工作台（支持 gl | vulkan | metal | webgpu 四后端）
./build/bin/genesis_demo --backend metal --scene audio

# 直接指定外部或内置 MP3 音源启动
./build/bin/genesis_demo --backend vulkan --scene audio --audio assets/audio/neon_pulse.mp3

# 指定内置音源预设（0..6）运行
./build/bin/genesis_demo --backend webgpu --scene audio --audio-preset 2

# 运行全部 18 项音频与音画联动单元测试（解码/循环/重采样/DAG/Solo/17种DSP/3D多普勒/反相FFT/ECS粒子/RTTI）
./build/bin/genesis_tests --filter Audio

# 运行跨四后端全工程 340 项单元测试 + 四后端 22 场景无头自检
./build/bin/genesis_tests --cross-backend
for b in gl metal vulkan webgpu; do ./build/bin/genesis_demo --backend $b --headless --selftest; done
```
