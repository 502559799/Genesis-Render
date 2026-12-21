# 序列帧与视频组件

短循环、需要透明通道或精确选帧的特效用 `SpriteAnimationComponent`（别名 `SequenceAnimationComponent`）。长片段用 `VideoComponent`，按需解码视频和音轨，不把整段视频展开成 RGBA 图集。新视频组件默认静音；启用 `Audio` 后通过引擎 `AudioServer` 混音。

操作流程和预期结果见 [macOS 验收](MEDIA_MAC_ACCEPTANCE.md)，基准、三种参考方案的取舍和剩余瓶颈见 [性能分析与优化方案](MEDIA_PERFORMANCE.md)。

## 体验示例

从仓库根目录运行，macOS 可加 `--backend metal`：

```sh
./build/bin/genesis_demo --scene video_sprite --no-ui
./build/bin/genesis_editor --scene assets/scenes/video_sprite_showcase.scene.json --workspace game
```

[示例场景](../assets/scenes/video_sprite_showcase.scene.json) 按 1280×720 布局。左侧是带时间码的视频，中间上方是按网格切分的往返动画，下方是六帧清单。右侧的 `WorldSequence` 复用同一图集，倒序播放。移动相机时，只有它随视角变化。

在编辑器 `Inspector → + Add Component... → 2D & UI` 中选择 `Sprite / Sequence Animation` 或 `Video Player`。从 `FileSystem` 把资源拖到 `Atlas Texture`、`Sequence`、`Video Path` 或 `Poster Texture`。屏幕叠加在 `2D` 排版、`Game` 验收；世界空间内容也会出现在独立 `3D` 视口。

同一实体可同时持有视频和序列帧。序列帧与旧 Sprite 共用一个 ECS 槽，不要重复添加。`Initial Frame` 是保存到场景的起始帧；`Seek Frame` 输入帧号回车，仅改变当前预览，`Go to Start` 返回起始帧。精确对照时先暂停。调整初始帧、移除组件等可撤销，预览游标不进撤销栈。

## 序列帧

已有规则图集时，给场景实体的 `components.sprite` 设置 `texture`、`columns`、`rows`、`frame_count`。若源素材是多张图片，可按[示例清单](../assets/textures/sequence_demo/demo.sprite.json)列出 `frames` / `files`，或用一个编号占位符：

```json
{
  "pattern": "frame_%04d.png",
  "start": 1,
  "count": 6,
  "columns": 3,
  "padding": 2,
  "fps": 12,
  "loop": true
}
```

1. 将清单保存为 `*.sprite.json` 或 `*.seq.json`。图片相对清单目录解析，也可写 `res://` 路径。`pattern` 支持 `%d` 或 `%01d` 至 `%09d`；可用包含末项的 `end` 替代 `count`。缺帧会报告错误。也可以在 Import 中把一张编号图显式设为 `Sprite Sequence / Frame Animation`，按同目录、同前缀、同扩展名的数字后缀排序导入。普通编号图片默认仍是单张纹理。
2. AssetPipeline 生成 `.gtex` 图集和 `.gseq.json` 描述符并跟踪源帧依赖。不同尺寸先居中补透明边；`trim_alpha` 使用所有帧共同的裁剪框，避免逐帧重心漂移。`padding` 扩展边缘像素；未留边时采样内缩半个像素。图集关闭 mipmap。单序列最多 4096 帧，图集每边最多 8192 像素，源帧和统一画布的 RGBA8 总量分别限 256 MiB；这不是整个导入过程的峰值内存保证。
3. 场景的 `sequence` 指向源清单或已生成的描述符。例如以下是实体的 `components` 内容：

```json
{
  "sprite": {
    "sequence": "textures/sequence_demo/demo.sprite.json",
    "screen_space": false,
    "size": 2,
    "billboard": true,
    "depth_test": true,
    "playing": true
  }
}
```

已有图集也可用 `sheet`、`atlas` 或 `texture` 指向一张图，用行列规则或 `frames` 选取不规则区域。例如在 `assets/textures/` 中给示例图集另建一个清单：

```json
{
  "atlas": "sprite_sheet.png",
  "fps": 10,
  "frames": [
    {"uv": [0, 0, 0.25, 0.5], "duration": 0.25},
    {"uv": [0.25, 0, 0.5, 0.5]},
    {"uv": [0.5, 0, 0.75, 0.5], "duration": 0.05}
  ]
}
```

- `uv` 是归一化的 `[左, 上, 右, 下]`，`rect` 是像素 `[x, y, 宽, 高]`。散图可用 `{"file":"a.png","duration":0.12}`。时长单位为秒、必须为正；可用顶层 `durations` 按帧给出。示例三帧时长依次为 0.25、0.10、0.05 秒。
- 场景省略 `fps` 或开启 `Use sequence timing` 时，继承清单帧时长或帧率；显式 FPS 使所有帧等长。同时省略 `loop` 和 `play_mode` 时继承清单循环设置。覆盖播放模式可选 `loop`、`once`、`reverse`、`pingpong`。
- `start_frame`、`end_frame` 从 0 开始、包含端点，`end_frame: 0` 表示到末帧。`speed: 0` 冻结时间，倒放用 `reverse`。

## 视频与绘制空间

```json
{
  "video": {
    "path": "media/sample.mp4",
    "autoplay": true,
    "loop": true,
    "speed": 1,
    "audio_enabled": true,
    "volume": 0.6,
    "bus": "Master",
    "frame": 0,
    "max_dimension": 0,
    "screen_space": true,
    "screen_position": [40, 80, 0],
    "size": 520,
    "keep_aspect": true
  }
}
```

- 支持本地视频或 `.gvid.json`，实际编码支持取决于 FFmpeg。`VideoStream (Media)` 导入探测元数据、生成描述符和可选 `.gtex` 海报，不转码。选中组件后点 `Apply Import Defaults` 才会将素材的 Loop、Speed、Audio 复制到实例；重导入不会强制修改所有实例。
- 场景显式 `playing` 优先于 `autoplay`。视频仅支持 `Once` 和 `Loop`。暂停时仍可解出指定帧；单次结束后再次播放会回到配置的起始帧。`Max Dimension` 输入后回车：0 使用原尺寸，非 0 限制 RGBA 输出最长边，减少转换和上传带宽，不改变 `Size`。输出安全上限为每边 8192、总计 16,777,216 像素。
- `Audio track: yes` 表示文件含音轨，不表示正在出声。`Audio` 控制当前实例；暂停、隐藏、移除、切换资源时停用对应混音声部。需使用有效总线且设备、总线和实例音量均打开。变速会改变音高。视频按时间戳播放，按帧定位使用估计帧率换算时间，可变帧率文件不保证帧号精确。
- `poster` 优先使用显式纹理，其次是可用的导入海报。首帧尚未到达、解码不可用时显示海报；若两者都没有则不绘制。桌面原生 WebGPU 可以使用 FFmpeg；`GENESIS_ENABLE_FFMPEG=OFF` 的原生 Player 可播放[导出时转换的移动短视频](P35_MOBILE_MEDIA.md)，不能直接解码原始 MP4。Emscripten 浏览器构建仍需准备海报。
- 两种组件都支持 `visible`、`tint`、`flip_h`、`flip_v`。屏幕空间按左上角逻辑像素坐标绘制，`size` 是单个数值宽度，不是 `[宽, 高]`；高度按单帧宽高比计算（视频关闭 `keep_aspect` 时为正方形）。世界空间以实体 `Transform` 为中心，`size` 为世界单位宽度，再应用缩放。`billboard` 让平面朝向各自视口的相机，关闭后使用实体朝向；`depth_test` 控制是否受场景深度遮挡。世界内容参与透明排序，定制管线须包含 `SceneTransparent`。
- 屏幕媒体在场景后处理之后、`AfterPost` 脚本特效之前合成，随后是屏幕文字和 `Overlay`（含 GameUI）。`z_index` 只影响媒体内部，不会把背景排到 HUD 前。屏幕精灵和视频海报默认与 GameUI 图片一样直接采样显示色；世界材质保留原来的线性光照路径。显式导入色彩空间仍优先于默认值。
- 屏幕媒体按 `z_index`、实体 ID 排序，同一实体且同层时视频后画。场景树眼睛与媒体自身 `visible` 取交集。导出针对运行时写入有效可见性，编辑器元数据保留本地开关。
- 读取场景时兼容 `sequence`、`sequence_animation`、`frame_animation`、`sequence_frame` 和 `video_player`，写出时只保留 `sprite`、`video`。`frame_id` / `initial_frame` 可作为初始帧输入，写出为 `frame`；不序列化解码器或正在推进的播放时间。

## 导出与验证

导出会重写包内相对路径，收集实际使用的图集、精简描述符、原视频及可用海报。多个实体引用相同序列时复用包内资源。包不依赖开发机的 `.genesis/imported`；若要修改源帧并重建图集，仍需保留源工程。

```sh
./build/bin/genesis_editor --headless --frames 5 --workspace game \
  --scene assets/scenes/video_sprite_showcase.scene.json --export-package /tmp/video_sprite.gpkg
./build/bin/genesis_demo --scene package --package /tmp/video_sprite.gpkg --width 1280 --height 720 --no-ui
./build/bin/genesis_tests --all-backends --filter video_sprite
./build/bin/genesis_tests --all-backends --filter pipeline
./build/bin/genesis_editor_tests
```

专项测试覆盖大时间步、帧选择与翻转、同帧主相机和独立编辑器相机像素、遮挡与公告板、海报、带音轨视频持续播放、暂停、循环、删除与重建。四后端指 macOS 上 OpenGL、Vulkan、Metal、原生 WebGPU；Web Player 编译通过不等于浏览器解码测试。

## 代码入口

- `src/genesis/assets/asset_importers.cpp` 和 `asset_pipeline.cpp`：清单校验、图集、视频探测、缓存和依赖重导入。
- `src/genesis/animation/media_playback.cpp`：播放推进、音频声部、纹理上传和预览；`src/genesis/media/`：FFmpeg、异步队列和 PCM 缓冲。
- `src/genesis/renderer/render_system_frame.cpp`：各视口透明阶段、屏幕叠加以及编辑器主场景跳过条件。
- `editor/ui/inspector_dock.cpp`、`viewport_2d.cpp`：属性和预览；`editor/bridge/scene_io_bridge.cpp`、`package_exporter.cpp`：显隐、相机、资产依赖和导出。
