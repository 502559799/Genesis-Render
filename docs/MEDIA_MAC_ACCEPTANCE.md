# macOS 验收：视频、序列帧、编辑器与资源包

从仓库根目录执行以下命令。先用 Metal 走通流程，再换 `gl`、`vulkan`、`webgpu`。这里的 WebGPU 指 macOS 原生 wgpu-native，浏览器构建见末节。组件参数详见 [媒体架构与格式](VIDEO_SPRITE.md)，基准复现见 [性能分析与优化方案](MEDIA_PERFORMANCE.md)。

## 1. 编译与入口

首次构建需 Xcode Command Line Tools、CMake、SDL2、FFmpeg 开发库。Vulkan 需要 LunarG Vulkan SDK 与 MoltenVK，确保当前终端能找到 SDK 和 ICD。未预置 wgpu-native 时先运行 `scripts/fetch_webgpu.sh`。已有构建目录沿用原生成器。

```sh
brew install cmake sdl2 pkg-config ffmpeg
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DGENESIS_BUILD_EDITOR=ON -DGENESIS_BUILD_DEMO=ON -DGENESIS_BUILD_TESTS=ON \
  -DGENESIS_ENABLE_FFMPEG=ON -DGENESIS_BACKEND_OPENGL=ON \
  -DGENESIS_BACKEND_METAL=ON -DGENESIS_BACKEND_VULKAN=ON -DGENESIS_BACKEND_WEBGPU=ON
cmake --build build -j8
./build/bin/genesis_editor --backend metal --workspace game \
  --scene assets/scenes/video_sprite_showcase.scene.json
```

配置时确认 `FFmpeg found`，运行时确认 `libavcodec direct mode` 和实际后端名称。仅设置 `GENESIS_ENABLE_FFMPEG=ON` 不代表已找到库。若 FFmpeg 未找到，先检查 `brew --prefix ffmpeg`，必要时在配置命令追加 `-DCMAKE_PREFIX_PATH="$(brew --prefix ffmpeg)"`。

示例有 7 个实体。左侧视频显示时间码，中间上方规则图集往返播放，下方为六帧清单，右侧为世界空间公告板。单独看 Demo：

```sh
./build/bin/genesis_demo --backend metal --scene video_sprite --width 1280 --height 720 --no-ui
```

## 2. 导入、动态添加与五个问题的复验

先用 `Save Scene As...` 另存场景。将自己的带音轨 MP4 放入 `assets/media/`，最好与示例横片宽高比不同。`FileSystem → Scan` 后搜索文件并选中，`Import → Import As` 应为 `VideoStream (Media)`。设置 `Loop Playback`、`Enable Audio Track`、`Default Speed` 和 `Bake Poster Thumbnail`，点 `Reimport`。检查日志无导入错误；导入产生 `.gvid.json` 和可选 `.gtex`，不会更改原 MP4。

1. **音频开关**。选 `VideoPlayer`，或新建 `Node3D`，选中后在 `Inspector → + Add Component... → 2D & UI → Video Player` 添加，拖动 `media/sample.mp4` 到 `Video Path`。确认 `Audio track: yes`。播放中反复开关 `Audio`，调 `Volume` 到 0 再调回，`Bus` 设 `Master`。关闭、暂停、隐藏、移除时该路应静音，重新启用能恢复；其他实例不应被一起静音。点 `Apply Import Defaults` 才会把素材的 Loop、Speed、Audio 复制到该实例。**听音不要使用 `--headless`、`--fixed-dt` 或 `--benchmark`**，它们使用确定性混音，不打开扬声器。
2. **新节点卡顿**。保留新节点，勾选 `Screen Space (2D)`，调 `Width (px)`、`Screen Position` 使其与原视频错开。播放超过 3 秒，试 `Once`、`Loop`、0.5×、2×；拖动视口分隔条、切换工作区，画面应持续更新。暂停后 `Seek Frame` 输入 40 回车，再输入 0；应能回到第 0 帧。长边较大的竖片可在 `Max Dimension` 输入 640 回车，再改回 0 比较。原尺寸解码仍可能受机器和素材限制。
3. **树显隐**。在 `3D` 和 `Game` 隐藏 `WorldSequence`，在 `2D` 和 `Game` 隐藏 `VideoPlayer`。另测试父节点、网格和粒子发射器的眼睛。画面中对应内容应消失，父级隐藏时子媒体也静音；恢复父级不应把组件自己关闭的 `Visible` 打开。切换粒子模拟播放不应重新显示已隐藏的发射器。编辑器网格、背景或其他实体不属于被隐藏的媒体。
4. **拖入新 MP4 崩溃**。让 `2D` 画布先显示视频，再从 `FileSystem` 将横片与新导入的竖片交替拖到同一 `Video Path` 至少 8 次，穿插播放、暂停、撤销、移除与重加。应没有崩溃、旧音轨残留或长时间停留在旧纹理。新首帧未到时允许短暂显示海报。
5. **包与编辑器不一致**。按下节让两个组件重叠，修改旋转、层次和初始帧，暂停后保存并导出。使用同一目标分辨率比较 `Game` 和 Demo；不要拿编辑器自由相机、2D 辅助框或正在推进的不同时间点直接对比。再建一个无相机、仅屏幕媒体的新场景重复导出，检查背景没有意外切换成编辑器轨道视角。

## 3. 序列帧、画布和空间

- 在 `FileSystem` 选 `textures/sequence_demo/demo.sprite.json`，确认 `Import As → Sprite Sequence / Frame Animation`。试着改列数、FPS、Padding、统一裁剪、过滤方式并 `Reimport`。应生成 `.gtex`、`.gseq.json`，场景依赖图集而非每帧读取散图。另复制一组编号 PNG 到新目录，将首张的 `Import As` 显式改为序列帧后重导入，检查分组；默认不能改变普通编号图片的纹理类型。
- 在同一节点或新节点添加 `Sprite / Sequence Animation`，拖清单到 `Sequence`。试 `Loop / Once / Reverse / Ping-Pong`、`Speed`、`Start Frame`、`End Frame`、`Playing`。取消 `Use sequence timing` 后可设统一 FPS。用 [变时长示例](VIDEO_SPRITE.md) 验证继承时长时第一帧停留最长。清空 `Sequence`，改用 `Atlas Texture = textures/sprite_sheet.png`、4 列 2 行、8 帧验证规则图集。
- `2D` 画布拖动屏幕媒体、旋转和缩放，检查 `Inspector` 数值同步。把视频与序列帧叠放，交替提高 `Z Index`，在 `Game` 中核对遮盖顺序。暂停并设视频 `Initial Frame = 34`、六帧清单 `Initial Frame = 3`。临时 `Seek Frame` 不应覆盖保存的起始姿势。
- 取消 `Screen Space (2D)`，把 `Width (units)` 设为 2，移动实体到相机前方。分别切换 `Billboard` 和 `Depth Test`，让一个立方体挡住它，切换 `3D` 和 `Game`；两边应各自按自己的相机朝向和深度绘制。

## 4. 保存、导出与加载

用 `Save Scene As...` 保存后重开，确认初始帧、音量、层次与显隐。点击 `Export .gpkg` 或 `Cmd+E`，选择 `/tmp/test-video.gpkg`，然后执行：

```sh
./build/bin/genesis_demo --backend metal --scene package --package /tmp/test-video.gpkg \
  --width 1280 --height 720 --no-ui
```

检查视频、序列帧、海报、相机、透明层次和音频开关。把包重新导入 Editor，检查组件不是额外烘焙的静态 Sprite。反复开关两份有同名材质的文档后导出，材质颜色应属于当前文档，数量不应随重开次数持续增长。

以下命令对内置场景单独导出并截图，不覆盖手工制作的包：

```sh
./build/bin/genesis_editor --backend metal --headless --frames 8 --workspace game \
  --scene assets/scenes/video_sprite_showcase.scene.json --export-package /tmp/media-showcase.gpkg
for b in gl vulkan metal webgpu; do
  ./build/bin/genesis_demo --backend "$b" --width 1280 --height 720 --headless --no-ui \
    --fixed-dt 0.016666667 --frames 90 --scene package --package /tmp/media-showcase.gpkg \
    --screenshot "/tmp/media-$b-package.png" || exit 1
  ./build/bin/genesis_demo --backend "$b" --width 1280 --height 720 --headless --no-ui \
    --fixed-dt 0.016666667 --frames 90 --scene video_sprite \
    --screenshot "/tmp/media-$b-source.png" || exit 1
done
```

可用装有 Pillow 的 Python 比较同一后端渲染的 RGB 数据：

```sh
python3 - <<'PY'
from PIL import Image, ImageChops
for backend in ("gl", "vulkan", "metal", "webgpu"):
    a, b = [Image.open(f"/tmp/media-{backend}-{name}.png").convert("RGB")
            for name in ("package", "source")]
    assert a.size == b.size == (1280, 720)
    diff = ImageChops.difference(a, b)
    print(backend, diff.getbbox(), diff.getextrema())
PY
```

`None` 且各通道范围为 `(0, 0)` 表示无差异。异步交付可能相差一帧；若只有时间码区域不同，先暂停并固定初始帧，再检查静态差异。编辑器自动化测试另有独立的暂停帧整图断言。

## 5. 回归命令与本机记录

```sh
./build/bin/genesis_editor_tests
for b in gl vulkan metal webgpu; do
  ./build/bin/genesis_editor --backend "$b" --headless --selftest || exit 1
done
./build/bin/genesis_tests --all-backends
# 可选：用自己的本地 H.264 文件覆盖换源测试的第二个素材
GENESIS_TEST_VIDEO=/absolute/path/to/portrait.mp4 \
  ./build/bin/genesis_tests --all-backends --filter video_sprite
```

- Apple M4 Max、Release、开启 FFmpeg：引擎 476 项运行、9865 个检查、0 失败，跨后端 `MATCH`。另跳过 9 项：3 项适配器不支持的原生 inline ray query，6 项只适用于 WebGPU 的测试在其他后端跳过。日志中的 19 条错误来自损坏包、非法资产、脚本等负例。
- 编辑器 293 个检查、0 失败，四后端 `--selftest` 均通过。包含无相机场景下暂停视频第 34 帧和序列第 3 帧叠放，导出前与运行时包加载后 640×360 整帧相同。示例包 10 个文件，在四个后端分别与原场景的 1280×720 截图比较，四组 RGB 差异均为零。
- `video_sprite` 专项 35 项、632 个检查、0 失败、0 跳过。使用 720×1558、30 fps、AAC 的真实竖片，在 ImGui 已记录旧纹理后每后端执行 8 次换源；最长边 160 时输出 74×160，2 倍速播放超过 2.1 秒。另验证了暂停不重复上传、离线混音启停、静音和重新定位。程序模拟的是换源时序，不替代鼠标拖放或扬声器听音。
- 已配置 Emscripten 的环境执行 `cmake --build build-web -j5 --target GenesisWebPlayer`，本机链接通过。首次构建可参考 `scripts/build_web.sh`。浏览器和 `GENESIS_ENABLE_FFMPEG=OFF` 只使用可用海报；这里只验证 Web 构建，未验证浏览器音视频播放。
