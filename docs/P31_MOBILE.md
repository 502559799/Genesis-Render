# P3-1 原生移动端 Player

从 Editor 的 `Game Center → Export mobile...` 或仓库根目录的 `tools/genesis_cli.py export-mobile` 构建。输入含 `genesis.project.json` 的工程目录、该清单本身或已有的 `.gpkg`。每个应用内置一个游戏包。

| 平台参数 | 运行环境 | 产物与签名 |
|---|---|---|
| `android` | arm64-v8a，API 28 起，Vulkan 1.1，目标 API 35 | `GenesisMobile-debug.apk`，本地调试签名，已执行 apksigner verify |
| `ios-simulator` | Apple Silicon 上的 arm64 模拟器，iOS 16 起，Metal | `GenesisMobile.app`，ad hoc 本地签名并校验 |
| `ios` | arm64 真机，iOS 16 起，Metal | `GenesisMobile.app`，仍需开发者签名与匹配的 provisioning profile |

C++ 均为 Release 构建。APK 名称中的 debug 指签名用途。默认命令不获取开发者证书、不生成 IPA 或 AAB。显式选择 `--format aab` 或 `--format ipa` 的签名发布流程见 [P3-4](P34_RELEASE.md)。

接入已有 Android 应用时，CLI 可使用 `--platform android --format aar`。固定游戏与宿主自带资源两种方式见 [M4-1 Android AAR](M41_ANDROID_AAR.md)。

对于场景中的 3DGS 扫描资产，可选 **SPZ LOD cap** 或 `--splat-lod 200000` 在导出副本中分层选点。Inspector 的 **LOD distance** 控制运行时降档。设置、适用范围和双端实测见[移动端分层 LOD](GAUSSIAN_SPLATTING.md#移动端分层-lod)。

含视频、音频或 WebP 的工程见 [P3-5 媒体转换、体积与验收](P35_MOBILE_MEDIA.md)。设备不依赖 FFmpeg；构建主机负责短视频与额外音频格式的离线转换。`--check-only` 也会执行临时转换并报告实际包大小。

## 在 Game Center 导出

默认保留全部可选模块。仅使用固定游戏包时，可以勾选 **Auto trim unused modules**。导出结果中会显示成品大小和省略的模块。详见 [M2-5 的选择与验收](M25_MOBILE_MODULES.md)。

1. `cmake --build build --target GenesisEditor -j 6`，重启 `./build/bin/genesis_editor --workspace center`。保存修改后选中游戏卡片，点 `Export mobile...`。`Projects` 读取磁盘工程；`Packages` 使用包内快照。二者不会自动同步。
2. 选择平台、输出目录（默认 `~/GenesisExports/` 下按来源和平台隔离）、画质及是否记录性能。可选填 App ID、App name、Icon（方形 PNG，最大 4096×4096）和 Build dir。`Build only` 后台构建，不操作设备。不要把输出目录放在源工程内。
3. Android 或 iOS 模拟器可选 `Build and install...`，核对设备、应用 ID 后再点 `Confirm build and install`。编译前检查在线设备；多台在线必须填写 Android 序列号或已启动的模拟器 UDID。CLI 等价参数是 `--install [--device 标识]`。只安装可信游戏；同 ID 会尝试覆盖，安装失败不会卸载旧包。iOS 真机仅构建。部署成功表示启动请求已发出，仍须检查 `Genesis ready` 和游戏画面。
4. 应用名默认取入口场景名，其次为包名。默认 ID 根据存档命名空间、内置游戏标识或包名和标题生成，与输出路径无关。复制工程若复用同一个存档命名空间，默认 ID 也相同；需并存时显式指定独立 ID。此前使用 `org.genesis.ion`、`org.genesis.fruit` 的安装须填回相应 ID 并使用原签名缓存，否则请并行安装。

## 导出前检查

```sh
python3 -B tools/genesis_cli.py export-mobile games/ion_overpass --platform android --check-only
python3 -B tools/genesis_cli.py export-mobile /tmp/game.gpkg --platform ios-simulator --check-only
python3 -B tools/test_mobile_export.py -v
```

`--check-only` 不要求 SDK、不调用设备，返回应用名、ID 和迁移清单。工程先临时打包，与旧 `.gpkg` 共用相同检查：入口、包路径、CRC、脚本语言、场景媒体组件。视频源缺失、格式不支持、超出短片限制、纯 JS 或声明 JS 的游戏会明确报错。预检不能发现任意脚本在运行时创建的组件。

旧精灵 `size: [宽, 高]` 只有在两维为正数、打包贴图可读且宽高比与图集单帧一致时，才在临时副本中转换为标量宽度；无法确认时报告具体文件和字段。不会修改原工程、原包、桌面校验规则、脚本和按键提示。旧版《果汁风暴》的 640×360 贴图对应 `[22, 12.375]`，可自动转换为 `22`。原游戏仍可能显示键鼠提示，作者应自行提供触屏文案。

## 准备工具链

- Python 3.9+、CMake、Ninja 和 SDL2 2.32.10 的完整源码。自定义图标和迁移旧尺寸还需 Pillow。用 `--sdl-source` 或 `GENESIS_SDL_SOURCE` 指定解压后的目录，包含 `include/SDL.h` 以及 Android 的 Java 源码。默认尝试本机 Emscripten 的 SDL2 源码缓存。原生构建不需要运行 Emscripten。
- Android 需要 SDK Platform 35、Build Tools 35、platform-tools、NDK r27 以上及 JDK 17 或 21。设置 `ANDROID_SDK_ROOT` 或 `ANDROID_HOME`，默认使用 `~/Library/Android/sdk`。可用 `ANDROID_NDK_HOME` 选择 r27d，否则选择 SDK 下最新的数字版本。将 JDK 的 bin 和 platform-tools 放入 PATH。直接调用 SDK 工具，不需要 Gradle。
- iOS 需要 macOS、已选中的完整 Xcode 和对应 SDK。模拟器验收还需要已安装的 iOS Runtime 和已启动的设备。用 `xcrun simctl list devices available` 选设备，必要时用 `xcrun simctl boot <UDID>` 启动。
- 从 Finder 启动时，Editor 可能不继承终端环境。可在忽略版本控制的 `build-mobile/toolchain.local.json` 中按需填写 `android_ndk`、`android_sdk`、`sdl_source` 字符串路径，例如 `{"android_ndk":"/path/to/android-ndk-r27d"}`。命令行和环境变量优先。未设置 `JAVA_HOME` 时会尝试使用 macOS 上 Android Studio 的内置 JDK。

## 用 Ion Overpass 复现

在本机 macOS 上可按实际安装位置设置以下变量。

```sh
export GENESIS_SDL_SOURCE="$HOME/emsdk/upstream/emscripten/cache/ports/sdl2/SDL-release-2.32.10"
export ANDROID_SDK_ROOT="$HOME/Library/Android/sdk"
export JAVA_HOME="/Applications/Android Studio.app/Contents/jbr/Contents/Home"
export PATH="$JAVA_HOME/bin:$ANDROID_SDK_ROOT/platform-tools:$PATH"
```

Android 选择一台 arm64 设备或模拟器。多台设备在线时在 adb 后加 `-s <serial>`。

```sh
python3 tools/genesis_cli.py export-mobile games/ion_overpass \
  --platform android --app-id org.genesis.ion -o /tmp/ion-android
adb install -r /tmp/ion-android/GenesisMobile-debug.apk
adb shell am start -W -n org.genesis.ion/org.libsdl.app.SDLActivity
```

iOS 模拟器有多台开机时将 booted 替换为目标 UDID。覆盖安装前先结束原进程。

```sh
python3 tools/genesis_cli.py export-mobile games/ion_overpass \
  --platform ios-simulator --app-id org.genesis.ion -o /tmp/ion-sim
xcrun simctl install booted /tmp/ion-sim/GenesisMobile.app
xcrun simctl launch booted org.genesis.ion
```

把输入替换为 Editor 导出的 Prism 包。以下示例显式复用旧测试 ID `org.genesis.player`，真机示例中的 ID 需换成开发者团队拥有的标识。

```sh
python3 tools/genesis_cli.py export-mobile /tmp/Prism.gpkg --platform android --app-id org.genesis.player -o /tmp/prism-android
python3 tools/genesis_cli.py export-mobile /tmp/Prism.gpkg --platform ios-simulator --app-id org.genesis.player -o /tmp/prism-sim
python3 tools/genesis_cli.py export-mobile /tmp/Prism.gpkg --platform ios \
  --app-id com.example.prism -o /tmp/prism-device
```

构建目录默认为 `build-mobile/<平台>`。用 `--build-dir` 覆盖时，每个平台独立使用一个目录。输出和编译缓存均放在输入工程之外，以免被打入游戏包。Android 调试密钥 `genesis-debug.p12` 保存在构建目录中，仅供本地测试。覆盖安装需要相同 ID 和签名。换机器或清理构建缓存后，若要保留旧存档，请使用原签名重新打包，或改 ID 并行测试。卸载会清除原存档。

### iOS 窗口与场景生命周期

iOS 27.2.1 上，使用 iOS 27.1 SDK 构建的旧版 SDL2 Player 在进入引擎前触发 UIKit 的 `NoSceneLifecycleAdoption` 检查并退出。新版 `Info.plist` 声明单个 UIKit 场景，由 `GenesisSceneDelegate` 把 SDL 持有的窗口绑定到对应的 `UIWindowScene`。SDL 创建 Metal 视图后再显示窗口，销毁前先隐藏。SDL 继续负责输入、前后台通知和内存警告。这里的 UIKit 场景与游戏的 `.scene.json` 相互独立。已有游戏包无需改动，旧版原生应用需重新构建和签名。

## 画质与场景优先级

`--tier scene|auto|low|medium|high` 为没有显式 `render.quality_tier` 的场景设置效果预算，默认 `scene` 保留原画质。可配合 `--quality adaptive` 使用，参见[效果档位、判级规则与验收](M24_EFFECT_QUALITY.md)。

`--quality` 为未指定分辨率的场景提供初始策略。Android 和 iOS 复用 [引擎动态分辨率控制器](P18_RESOLUTION.md)，比例按每条边计算，预算指 GPU 耗时，不是锁帧承诺。

- `adaptive`（移动端默认）：从 100% 开始，在 50%–100% 间调节，预算 16.67 ms。
- `quality`：从 100% 开始，在 75%–100% 间调节，预算 33.33 ms。
- `performance`：从 75% 开始，在 50%–75% 间调节，预算 16.67 ms。
- `scene`（桌面默认行为）：不额外开启自适应，未配置时为固定 100%。

场景 `render` 中只要显式设置了 `dynamic_resolution` 或 `render_scale`，就按场景配置执行，包括固定 100%。单独设置 `min_render_scale` 或 `target_gpu_ms` 只覆盖相应参数。运行时修改仍生效。旧 Editor 可能已经把默认值写成了显式配置；在 `Scene resolution / VRS` 勾选 `Use Player resolution defaults`，保存并重新导出即可恢复继承。取消勾选或编辑模式、比例则固定为该场景自己的策略。

标准管线只调整 3D 场景目标，不改窗口、最终 HUD、触控和自定义离屏纹理尺寸。自定义管线保留自己的尺寸。通常每四帧异步采样一次，移动 Auto 在启动校准期逐帧采样。持续超预算时降低比例，持续有余量时回升。连续 3 个有效样本超过 250 ms 时可直接降到策略下限。若缺少有效 GPU 时间戳，保持当前比例，不用 CPU 帧时或垂直同步等待代替。

## 真机性能复测

建议先用独立 ID 测试，不替换 `org.genesis.ion` 或其存档。以下命令假定设备上还没有安装该诊断包；若系统提示，请在设备端确认。安装被拒绝时不要卸载原游戏。

```sh
python3 tools/genesis_cli.py export-mobile games/ion_overpass \
  --platform android --app-id org.genesis.ioncheck --quality adaptive --profile \
  -o build/mobile/ion-android-check
adb install build/mobile/ion-android-check/GenesisMobile-debug.apk
adb shell am start -W -n org.genesis.ioncheck/org.libsdl.app.SDLActivity
adb logcat --pid="$(adb shell pidof org.genesis.ioncheck)" -s SDL/APP
```

`--profile` 默认关闭。开启后，约每两秒记录一条 `Genesis profile`，复用同帧已有采样，最多等待 12 帧返回结果，不阻塞 GPU。iOS 模拟器使用 `xcrun simctl launch --console booted <应用 ID>`。分别在标题、驾驶和前后台切换后采样，记录热机状态和同一场景至少 30 秒的数据：

1. `fps` 是引擎统计值，`frame_ms`、`render_cpu_ms`、`upload_ms` 和 `gpu_ms` 是抽样帧耗时。上传包含在 CPU 渲染工作中，CPU 与 GPU 也会重叠，不要相加。`gpu_ms=-1` 表示没有及时拿到该帧数据。
2. `scene` 是 3D 像素尺寸，`output` 是最终输出尺寸。`source=gpu` 表示已收到时间戳；`awaiting_gpu`、`no_gpu_timing`、`fixed`、`custom` 分别表示等待、缺少有效采样、固定比例和自定义管线。核对 `draws` 和画面，避免将少画内容误认为提速。
3. 用相同签名和独立 ID，分别重打 `--quality scene` 和 `--quality adaptive`，用 `adb install -r` 仅覆盖诊断包，对比相同场景的帧率、3D 尺寸与文字清晰度。两包都包含上传优化，这组对照只衡量分辨率策略。测试结束后可用 `adb uninstall org.genesis.ioncheck` 删除诊断包及其独立存档。

长时验收时先固定屏幕亮度、刷新率、供电和画质档位。每个版本冷机开始，分别记录起跑前、连续驾驶第 5、10、15 分钟和前后台恢复后的数据。另开终端执行下列只读命令；多台设备在线时追加 `adb -s <serial>` 中的设备参数：

```sh
app=org.genesis.ioncheck
adb shell pidof "$app"
adb shell dumpsys meminfo "$app"
adb shell dumpsys thermalservice
adb shell dumpsys battery
adb shell dumpsys SurfaceFlinger --list | rg -F "$app"
```

观察进程是否重启、总 PSS 是否持续增长、热状态与 GPU 耗时是否同步升高。部分 ROM 不提供热状态；电池温度不是 GPU 温度。用 `adb shell 'dumpsys SurfaceFlinger --latency "实际 SurfaceView 层名"'` 读取最近的呈现时间戳，略过第一行刷新周期及第二列为 0 或 INT64_MAX 的无效行。单个窗口只有约 2 秒，不要把短时 FPS 或每 2 秒一帧的 `--profile` 抽样当成长时逐帧统计。

### 上传路径与证据边界

集成 GPU 的 Vulkan `CpuToGpu` 流式上传优先使用主机可见且缓存一致的内存，按实际分配属性决定是否跳过刷新。不支持一致内存时，仅对本帧 CPU 独占的 uniform / vertex 环形缓冲区按分配合并脏区，在计算、图形或即时提交前刷新；在途帧按 `nonCoherentAtomSize` 隔离。其他非一致映射写入保持即时刷新，不改变独显的内存位置偏好、读回或光追专用缓冲区的分配策略。

Redmi Note 9 Pro 原版本在 Ion 标题页 2400×1080 的整帧中位数为 170.39 ms，其中上传 167.94 ms。独立诊断实验将 89 次写入的缓存刷新耗时从 162.79 ms 降至 0.024 ms；实验版在 2400×1080、1800×810、1200×540 下短测分别为 24.64、35.88、57.48 FPS。

12 月 18 日，Redmi 已成功覆盖安装 Ion 自适应包，SurfaceFlinger 两个约 2.2 秒采样窗口分别为 57.55、57.99 FPS。独立安装的《果汁风暴》短测约 53.4 FPS。两者均输出 2400×1080。这些是当日安装包的合成器短时数据，不代表后续通用导出与多指改动后的持续帧率。长时间驾驶、发热、功耗和内存仍需复验。

iOS 模拟器上，Ion 性能档采样为 `scene=1917x884 output=2556x1179 source=gpu`。与原生分辨率截图对比，Start Run 按钮的青色区域像素掩码一致。该结果用于校验分辨率分离，不代表真机帧率或功耗。

### 桌面回归（M4 Max）

12 月 19 日，`SDL_AUDIODRIVER=dummy build/bin/genesis_tests --all-backends` 共 705 项，683 通过，22 跳过，38,113 次检查无失败，跨后端图像比对通过。`build/bin/genesis_editor_tests` 的 604 次检查通过。另用 `GENESIS_VK_STAGING_WRITES=1` 强制 Vulkan 备用上传路径运行 `--backend vulkan --filter p31_mobile`，143 次检查通过。非一致内存的脏区合并有 CPU 单测，不能替代支持该内存类型的设备实测。

`ctest --test-dir build --output-on-failure -R '^genesis_(mobile_export|studio|game_library)_tests$'` 三组通过，含 7 项移动导出测试。从未改动的《果汁风暴》工程直接导出 Android APK 和 iOS 模拟器应用，两份内嵌 `boot.gpkg` 逐字节相同，包含 32 个文件。用桌面 Player 分别在 OpenGL、Vulkan、Metal、WebGPU 加载该包（1200×540、固定步长 1/60 秒、种子 42），点击开始，等待 30 帧，再用 6 帧从 (370, 255) 划到 (830, 255)。四端均切中 2 个水果、得 40 分，暂停和继续后计分不变，未报告缺字。该回放验证包和游戏逻辑，不代替系统触摸、真机字体或性能验收。

Ion 在 GL、Vulkan、Metal、WebGPU 各通过 5 项工程和打包测试。另对优化前、后两版 Player 用相同输入回放起跑、暂停、恢复、转向和加速（640×360、固定步长 1/60 秒、种子 42），逐后端比较状态及两张驾驶帧。游戏状态一致，8 组截图最大通道平均误差均为 0。

性能对照使用 Ion 标题页，`genesis_player --playtest-ipc` 以 `headless=true`、1280×720 打开工程，记录 `act` 执行 `wait` 的墙钟时间除以帧数。关闭模拟器、其他测试和编译，使用 `SDL_AUDIODRIVER=dummy`。这是桌面离屏吞吐，包含 IPC 开销，不是窗口呈现帧率。

- 新旧版本交替先后顺序，各启动四轮，每轮 6 段 × 120 帧，去掉首段，先取每轮中位数再取四轮中位数。新版本耗时变化：GL +3.38%、Metal +2.18%、Vulkan −0.68%、WebGPU −0.94%。
- 为减少进程启动和负载变化的影响，新旧进程同时驻留、依次跑帧，每段交换先后顺序。各预热 2 段，再测 12 段 × 240 帧。每帧中位数（旧 → 新，ms）：GL 4.3709 → 4.4009、Metal 0.3503 → 0.3496、Vulkan 0.3608 → 0.3573、WebGPU 0.7253 → 0.7344。

复测中各后端中位数变化在 −0.95% 到 +1.25% 之间，首轮 GL、Metal 的耗时增幅未稳定复现。这组测试未观察到明显持续退化，不覆盖独显、真实呈现或长时间热降频。

## 触摸和安全区

`input.touch_enabled` 表示启用了触控画布，在首个触点出现前和所有手指离开后仍为真。用它选择操作提示和虚拟控件，不要用 `#input.touches` 判断设备类型。`2d_top_down` 模板已按此方式适配；已有工程需在游戏脚本中接入对应动作，导出不会猜测键位。

`input.touches` 是按按下顺序排列的本帧快照。用 `touch_id` 和 `finger_id` 共同标识触点，读取 `start`、`position`、`delta`（逻辑画布单位）及 `pressed / moved / down / released / cancelled`。同帧按下抬起仍可见；失焦或切到后台取消触点。主指继续映射为鼠标，同一动作不要把两路事件叠加处理。

`renderer.safe_area` 提供逻辑单位的四边 `left / top / right / bottom` 边距和可用 `width / height`。iOS 读取 UIKit；Android API 30+ 在窗口尺寸与 SDL 匹配时读取 WindowInsets。取不到时 `available=false`、边距为 0、可用范围为整个逻辑画布，包括 API 29 的 Redmi。安全区不强制改动已有布局。

在现有 UI 帧中可选用虚拟摇杆；返回单位圆内的 `vec2`，向右、向下为正，默认死区为半径的 12%。按下起点必须在摇杆范围内；第二根手指可以同时点击按钮。Editor 可用鼠标预览。示例不自动注入任何游戏：

```lua
-- 在本帧 game_ui:begin() 之后，物理子步之前调用一次
if input.touch_enabled then
    local area = renderer.safe_area
    local y = renderer.height - area.bottom - 88
    local move = game_ui:joystick("move", area.left + 88, y, 64)
    local tap = game_ui:button("boost", "Boost", renderer.width - area.right - 144, y - 28, 120, 56)
    local boost = tap or game_ui:buttonDown("boost")
    -- 把 move 和 boost 传给与键盘共用的移动、加速逻辑
end
```

`button` 返回按下瞬间的点击，适合启动、开盾等单次动作。`buttonDown(id)` 查询本帧已经绘制的按钮，只有从该按钮内按下且仍在其范围内按住时才返回真（触屏）。持续射击等动作要合并两个结果，避免同帧按下并抬起时漏掉短点。

桌面 Player `--playtest-ipc` 可用 `open` 的 `headless:true, touch:true` 启用触控回放。`act.actions` 中的 `touch_down`、`touch_move`、`touch_up` 接受整数 `finger` 和逻辑坐标 `x,y`，每个事件推进一帧。运行 `python3 tools/test_editor_game_studio.py --games 2d_top_down` 验证同一包的键盘与触摸路径；还需用手机检查安全区和操作手感。

## 人工验收

1. 启动 Ion，确认横屏、车辆比例正常，标题和按钮没有被裁切。点 **Start Run** 后速度与里程更新。尽快点 **Pause** 应出现 **Pit Stop**，点 **Resume** 继续。碰撞进入 **Impact**，点 **Retry** 重开。记录最高分，切到后台再覆盖安装，冷启动后核对 **Best**。
2. 启动 [Prism](P25_PRISM.md)，核对顶栏 Metal 或 Vulkan。点 **Tiles** 后看到橙色网格。返回系统桌面再切回应用，确认保持当前开关。点 **Split**，左边恢复直接光，右边保留网格。关闭 Tiles 后再看画质。进程若被系统回收，冷启动只恢复游戏主动保存的数据。
3. 用 Android 的 `adb logcat -s SDL/APP` 或 iOS 的 `xcrun simctl launch --console booted org.genesis.player` 检查 `Genesis ready`、`Genesis suspended`、`Genesis resumed`。同一 PID 的后两条表示应用恢复而非重启。
4. 在 `Game Center` 分别从旧工程与 `Packages` 中对应的 `.gpkg` 构建，检查 `app_id` 一致且原工程未变动。用《果汁风暴》验证中文、三个模型、触屏划切计分、暂停及恢复。对包含虚拟摇杆的游戏，按住摇杆同时用第二根手指点按钮，再切后台并返回，确认没有卡住的方向或按键。

## 实现边界与验证范围

- [原生入口](../tools/genesis_player.cpp) 复用 PlayerSession、场景加载、Lua、Jolt、渲染和存档。[移动端启动](../mobile/mobile_boot.cpp) 直接读取应用中的游戏包，Android 无法直接读取时回退到复制。默认字体仍复制到私有目录。再次启动会验证已有提取缓存，失效时重建。存档在可写目录下的 `.genesis_save`，独立于 `.package_cache`。运行时关闭自动重导入，进入后台时暂停模拟和音频并刷写脏存档。Android 恢复时重建 Vulkan 交换链，收到低内存事件时收缩 CPU 缓存。
- [坐标映射](../src/genesis/platform_layer/mobile_viewport.hpp) 按屏幕比例扩展 960×540 逻辑画布。脚本、最终 2D 绘制和触摸共用坐标。3D 与离屏纹理仍按渲染目标的像素尺寸工作。当前只提供横屏。键盘专用游戏需要自行补触控按钮。Android 尝试系统 Noto CJK 和 DroidSansFallback，具体字形覆盖取决于设备安装的字体。
- 当前不含 V8、FFmpeg 视频解码、外部 AI CLI 或 Lua 的系统命令执行。仅含 JS 脚本或声明 JS 的包会在构建前报错。混合包中依赖 JS 的逻辑仍不可用。
- 本轮跑过 Pixel 3a API 35 arm64 模拟器的 Vulkan 和 iPhone 16 iOS 18.1 模拟器的 Metal。两端都检查了 Ion 标题、Prism 渲染和前后台恢复。Android 还用系统点按验证了重试、暂停、覆盖安装保留最高分及 Prism 的按钮。iOS 的 Prism 按钮通过独立测试包在 SDL 触摸入口回放，正式包无回放代码。XCTest 未能完成系统级点按。iOS 启动时可见 SDL UIKit 的 `Unbalanced calls to begin/end appearance transitions` 警告，实测能显示并恢复画面。iOS 真机仅完成交叉编译，签名与安装待验证。两平台的真机性能与功耗还需专项测试。
- 桌面可执行 `build/bin/genesis_tests --filter p31_mobile --all-backends` 回归参考画布、同帧按下松开、拖动增量、非一致上传范围、场景保存重载与双分辨率；用 `--no-gpu` 只跑 CPU 部分。将过滤器依次换为 `p18_resolution`、`p17_async_compute`、`p15_gpu_driven`、`p25_prism` 复验相关路径。运行 `GENESIS_STUDIO_GPU=metal python3 -B tools/test_ion_overpass.py -v` 核对操作、存档与 Editor 导出包画面，另用 `gl`、`vulkan`、`webgpu` 重复。

## Android 真机启动回归

在 Redmi Note 9 Pro（Android 10，API 29）上，旧版 Ion 启动时因探测 Linux 的 `/dev/dri/renderD128` 得到权限错误，未捕获的 `filesystem_error` 导致 SDLThread 收到 SIGABRT。该路径属于 VA-API 编码设备。现仅在启用 FFmpeg 的 Linux 构建中由 FFmpeg 直接探测，设备不可用时禁用对应编码器。Android 不需要额外权限。

修复包已在该机用原签名覆盖安装，冷启动可见 Vulkan 渲染的 Ion 标题画面。复测时可在启动前关闭测试游戏，执行以下命令并确认 PID 在启动完成后保持不变。检查日志时按本次 PID 过滤，避免误读旧版留下的崩溃记录。

```sh
adb shell am start -W -n org.genesis.ion/org.libsdl.app.SDLActivity
pid=$(adb shell pidof org.genesis.ion)
sleep 10
test -n "$pid" && test "$pid" = "$(adb shell pidof org.genesis.ion)"
adb logcat -d --pid="$pid" -s SDL/APP libc
```

若系统拒绝 ADB 的 `INJECT_EVENTS`，在手机上手动点按 Start Run 即可，无需调整设备安全设置。
