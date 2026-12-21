# P3-5 移动端短视频、音频与纹理

`Game Center → Export mobile...` 和 `genesis_cli.py export-mobile` 使用同一条本地转换流程。适用于 Android APK / AAB、iOS 模拟器、真机 `.app` 和 IPA。**移动副本里的媒体仍沿用原资源路径，但内容可能已经转换。** 不要把它当成原始 MP4 交给外部播放器；请保留原工程和原始 `.gpkg`。桌面工程不变，浏览器仍需要视频海报。

## 手工验收

Mac 需要 [移动工具链](P31_MOBILE.md)、`ffmpeg`、`ffprobe`；样例和静态 WebP 转换需要带 WebP 支持的 Pillow。普通 WAV、MP3、PNG、JPEG 游戏不要求安装 FFmpeg。只处理可信的本地素材。

```sh
cmake --build build --target GenesisEditor GenesisPlayer GenesisTests -j8
# 生成新的样例包；如已存在，复用原文件或换一个文件名。
python3 -B tools/mobile_media_sample.py -o build/p35/MediaCheck.gpkg
python3 -B tools/genesis_cli.py export-mobile build/p35/MediaCheck.gpkg \
  --platform android --app-id org.genesis.media.p35 --check-only
python3 -B tools/genesis_cli.py export-mobile build/p35/MediaCheck.gpkg \
  --platform android --app-id org.genesis.media.p35 -o build/p35/final/android
```

`--check-only` 会实际检查和转换临时副本，不构建、不安装。查看 `migrations`、`source_package_bytes`、`mobile_package_bytes`；最后两项是包大小，不是整个 APK 或 GPU 显存。iOS 模拟器换用 `--platform ios-simulator -o build/p35/final/ios-simulator`。也可以在新版 Editor 的游戏卡片选 `Export mobile...`，用同一独立 ID 选择 `Build only`，完成后显示转换数量和包大小。选择安装前核对设备、应用 ID，避免替换已有游戏。

1. 启动 **Genesis Media**。中间是带时间码的三秒彩条，顶部帧号持续更新并循环。两侧绿色三角是相同图案的 PNG 和无损 WebP **纹理对照图**，边缘、透明度和尺寸应相同，不是按钮。
2. 点击 `Mute`，视频继续，音轨立即停止；此时 `Tone` 仍应发出短音。再点 `Unmute`，声音恢复。视频默认由组件的 `audio_enabled` 控制，不强制打开所有游戏的声音。
3. `Pause` 停住画面和视频音轨，`Seek 1s` 应跳到约一秒（组件从 0 计数，界面从 1 计数）。点 `Play`，在 `2x` 和 `1x` 之间切换，观察速度、音高及循环。切到后台后音频暂停，返回后恢复且不会叠播。
4. 负例：从工程移除被引用的 MP4 或改成损坏文件再预检，应报告对应路径，不应用旧海报冒充可播放视频。再用原工程导出，应用 ID、脚本和存档命名空间保持不变。

## 适用范围与成本

- 视频：`Video` / `video_player` 场景组件支持路径和 `.gvid.json` 描述符，描述符的 `source` 可相对它所在目录。包内 MP4、MOV、M4V、MKV、WebM、AVI、H.264、MPEG、OGV、FLV 等按本机 FFmpeg 支持情况离线转换，包括脚本运行时换源的候选素材；GIF 只处理显式视频引用。工程里请移走不发布的素材。使用第一路非封面视频和可选第一路音轨，不支持网络、字幕、视频透明度或多音轨选择。按编码像素方向读取，建议预先烘焙旋转、使用方形像素和恒定帧率。
- 单段最长 120 秒、最多 60 fps / 7200 帧，长边超过 1280 时等比缩小；变帧率归一为固定帧率，不保证逐帧对应。单段转换后最多 128 MiB，全部视频最多 256 MiB。超限请先裁剪、缩短或降低源分辨率，不静默截断。
- `GVID0001` 使用小端头、每帧绝对偏移、独立 JPEG 和可选 48 kHz 双声道 S16LE PCM。原生 `VideoQueue` 在工作线程按播放时钟定位与解码，复用 `VideoAudioStream`、`AudioServer` 和已有纹理上传。播放无需在手机上安装 FFmpeg；这是软件解码，**不是硬件 H.264 解码或长片流媒体方案**。独立帧利于定位，但通常比原 MP4 大，JPEG 也有损。
- 单独音频：保留 WAV/MP3，单路单声道或双声道 AAC、M4A、Ogg/Opus 和 FLAC 转为 PCM WAV。静态 RGB/RGBA WebP 转 PNG；动画 WebP 不按静态图降级。普通 PNG 只重压经过 CRC 检查的 IDAT，保留原始扫描线与元数据，仅在文件更小时替换。这里优化的是存储，不提供 ASTC/ETC2 GPU 压缩。音频和 WebP 输入单项最多 32 MiB，转换结果单项最多 64 MiB，音频和纹理转换总量最多 256 MiB。
- 移动启动包优先只读映射，失败时沿用文件读取。解包时对至少 1 MiB 的压缩条目分块解压，64 KiB 输出缓冲，校验长度和 CRC 后替换文件。未压缩条目直接校验后写出。启动仍会写应用私有缓存，需预留磁盘空间。

## 自动验证

```sh
build/bin/genesis_tests --filter p35 --no-gpu
python3 -B tools/test_mobile_formats.py -v
python3 -B tools/test_mobile_video.py -v
GENESIS_STUDIO_GPU=metal python3 -B tools/test_mobile_video.py VideoTests.test_player -v
ctest --test-dir build --output-on-failure -j2
```

本机样例中，PNG 从 65,754 降至 770 字节；320×180、90 帧视频含音轨从 123,914 增至 1,342,938 字节。整个 `.gpkg` 从 126,473 增至 798,295 字节。实际体积依素材、压缩器和版本而异。另用已通过触控验收的《星穹穿梭》做工程预检，五张 PNG 无损重压，包从 1,723,891 降至 1,723,572 字节。

桌面 Metal、Vulkan、OpenGL 和原生 WebGPU 回放已验证视频帧推进、暂停定位、倍速、音频开关、独立音效播放请求和双纹理对照。Android APK、iOS 模拟器和未签名真机 `.app` 内置载荷逐字节一致；iPhone 16 / iOS 18.1 模拟器 Metal 以 2556×1179 启动并确认视频区域连续变化。模拟器画面与桌面回放不替代手机听感、音画同步、发热和多视频压力测试。iOS 正式身份签名另见 [P3-4](P34_RELEASE.md)。

本轮还用同一媒体样例验证了临时密钥 AAB → 通用 APK 还原和 `codesign -s -` 本地 IPA 归档往返，均与转换后的包比对通过。两项都未使用正式发布身份，未上传商店。
