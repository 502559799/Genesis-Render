# M4-1 Android AAR

已有 Android 应用可通过 [GenesisActivity.launch](../mobile/aar/GenesisActivity.java) 打开横屏全屏游戏。宿主保留启动页、包名、图标、主题和签名。系统返回键结束播放页，回到原来的应用。当前支持 Android 9 / API 28 起、arm64-v8a、Vulkan 1.1，每个应用打包一个游戏。

## 选择交付方式

从仓库根目录执行。导出依赖沿用 [原生 Player 工具链](P31_MOBILE.md#准备工具链)，导出库无需 Gradle、签名或已连接的设备。

| 方式 | 输入 | 宿主需要准备的内容 |
|---|---|---|
| 内置游戏 | 工程目录、项目清单或已有的 `.gpkg` | 只依赖 AAR。更换游戏后重新导出，可用 `--modules auto` |
| 通用库 | 省略游戏路径 | 依赖 AAR，并在宿主模块提供 `src/main/assets/genesis/boot.gpkg`。可复用同一个库重新打包宿主，保留全部模块 |

```sh
python3 -B tools/genesis_cli.py export-mobile games/ion_overpass \
  --platform android --format aar --check-only
python3 -B tools/genesis_cli.py export-mobile games/ion_overpass \
  --platform android --format aar -o build/m41-review/bundled
python3 -B tools/genesis_cli.py export-mobile \
  --platform android --format aar -o build/m41-review/sdk
```

两条构建命令都输出 `GenesisPlayer.aar`，请使用不同目录。结果中的 `game_asset` 为 `bundled` 或 `host`。可使用 `--quality`、`--tier`、`--profile`。包名、图标、安装、版本和签名选项仅用于应用导出。

内置游戏经过移动包预检和媒体转换。通用库没有游戏可供扫描，`--check-only` 只能检查参数。对宿主准备的包另行运行带游戏路径的预检。若 `migrations` 非空，直接使用内置游戏方式可获得已转换的资源。避免在宿主中用同名文件覆盖内置游戏，尤其是经过 [模块裁剪](M25_MOBILE_MODULES.md) 的版本。

## 接入宿主

将 AAR 放入应用模块的 `libs/`，参考 [示例 Gradle 配置](../mobile/android-host/build.gradle) 和 [启动代码](../mobile/android-host/src/main/java/org/genesis/aarhost/MainActivity.java)。在主线程从现有 Activity 调用。

```groovy
android {
    defaultConfig {
        minSdk 28
        ndk { abiFilters 'arm64-v8a' }
    }
    androidResources { noCompress += 'gpkg' }
}
dependencies {
    implementation files('libs/GenesisPlayer.aar')
}
```

```java
if (!org.genesis.player.GenesisActivity.launch(this)) {
    android.widget.Toast.makeText(this, "请检查游戏包和设备支持", android.widget.Toast.LENGTH_LONG).show();
}
```

`false` 表示 64 位 ARM 或 Vulkan 要求未满足，或启动包缺失、为空、不可读。`true` 表示已请求打开播放页。运行时仍需检查包格式、引擎初始化和首帧。包保持未压缩时可以直接读取 APK 中的资源。

- [库清单](../mobile/aar/AndroidManifest.xml) 只声明非导出的播放页和可选 Vulkan 特性，不添加桌面图标与权限。播放页使用宿主的私有 `:genesis` 进程。宿主若在 `Application.onCreate` 初始化单例或统计服务，需要考虑该方法也会在播放进程执行。存档、字体和缓存位于 `filesDir/genesis-player/`。
- 库含 SDL2 的 Java 类、JNI 保留规则、`libSDL2.so`、`libgenesis_player.so` 和默认字体。宿主应保留 `assets/genesis/` 路径，避免重复引入 SDL2 或另一个 Genesis AAR。支持由 APK 直接加载原生库，无需设置 `extractNativeLibs=true`。
- 本项只交付独立 Activity。宿主 View / Surface、透明合成、离屏输出、多实例和运行时换包按后续路线分别验收。iOS XCFramework 等真机接入后单独验证。

## 复现验收

[独立宿主示例](../mobile/android-host) 使用 Gradle 8.9、Android Gradle Plugin 8.7.3、JDK 17 或 21、SDK 35。示例只引用本地 AAR。已安装 Gradle 8.9 时可运行以下命令，首次构建需解析 Google 和 Maven Central 的插件依赖。

```sh
mkdir -p mobile/android-host/libs
cp build/m41-review/bundled/GenesisPlayer.aar mobile/android-host/libs/
gradle -p mobile/android-host assembleDebug assembleRelease
adb -s "$SERIAL" install mobile/android-host/build/outputs/apk/debug/GenesisHost-debug.apk
adb -s "$SERIAL" shell am start -W -n org.genesis.aarhost/.MainActivity
```

将 `SERIAL` 设为 `adb devices` 中的目标设备。Debug 使用 Gradle 调试签名，Release 开启 R8，默认未签名。已安装同名应用时先确认签名一致，保留原有数据。若要验证通用库，将示例复制到另一个目录，改用 `sdk/GenesisPlayer.aar`，把 `assets/packages/gomoku.gpkg` 放入该示例的 `src/main/assets/genesis/boot.gpkg`。

1. 打开 **Genesis Host**，点 **启动游戏**，确认横屏出画，按系统返回键回到原来的宿主页。再次进入并重复返回。首次使用全屏时先关闭 Android 导航提示。
2. 在游戏仍在运行时按 Home，从桌面图标打开同一个应用，确认游戏继续渲染。如果宿主的其他页面覆盖了游戏，在该页再次调用 `GenesisActivity.launch(this)` 应恢复已有画面。只有真正退出播放页时才应出现 `Finished main function`。
3. 可在专用测试设备运行以下回归。脚本会停止并重新启动示例，先检查从桌面图标及宿主按钮恢复同一个 SDL 窗口，再检查两次完整启动和退出，以及两个进程的存活情况。默认使用 ADB 模拟返回键。MIUI 限制模拟按键时，加 `--return-via manual` 后按提示手动返回，或用 `--return-via host` 测试宿主通过 Activity 栈关闭播放页。后者不覆盖实体按键或手势。

```sh
python3 -B tools/test_mobile_export.py
python3 -B tools/test_mobile_aar_device.py --device "$SERIAL"
```

## 验证记录

2026-12-29 构建了内置核心稳定性验收场景的 AAR（1.0.1 示例使用 5,548,518 字节的库，开性能日志）和通用 AAR（5,489,456 字节，默认画质策略，关性能日志）。两个宿主均完成 Debug 与 R8 Release 构建。设备使用本地调试密钥签名的 R8 产物。签名、16 KiB ZIP 对齐、原生库与游戏包内容一致性均已核对。复用同一 CMake 缓存导出普通 APK 后，入口恢复为 `libmain.so`。

### 1.0.1 重入修复

在 Redmi 上，旧版从 ADB 进入游戏后再由桌面图标重开，可能出现「宿主页 → 暂停的游戏页 → 新宿主页」。从顶层再次启动时，SDL 报 `Android only supports one window`，新播放页随即关闭。初版测试每次都先销毁游戏页，漏掉了此路径。

现在示例会关闭重复的桌面入口。AAR 在同一任务内使用 `FLAG_ACTIVITY_REORDER_TO_FRONT` 恢复已有游戏页，保留覆盖它的宿主页，避免创建第二个 SDL 窗口。接入时使用 `GenesisActivity.launch`，不要绕过它直接创建 Activity。此修复不提供跨任务多实例支持。

Android 15 模拟器按相同顺序复现了旧版错误。更新后两版宿主均可从桌面图标及覆盖的宿主页恢复同一播放线程，随后可正常退出并重新启动。另用实际点按复测，确认验收场景持续显示 `PASS / 50 SCENE CHANGES / Vulkan`。

Redmi Note 9 Pro 已从 1.0 覆盖更新到 1.0.1（versionCode 2）。两轮各 50 次切场均通过，第 309 帧均报告 0 个错误。第一轮从桌面图标和新宿主页重进，均恢复原播放线程，两轮退出均记录到 `Finished main function`。额外复测时，原播放页从任务栈第 1 位移至第 2 位，ActivityRecord 标识保持一致。恢复后持续出帧，Vulkan 输出、图层及活动缓冲区均为 2400×1080，实机截图可见烟雾、火花和玻璃特效。

MIUI 限制 ADB 注入按键。真机测试用示例的 `play` 参数调用启动按钮的 `performClick()`，通过宿主 Activity 栈返回。用已安装的内置验收包可以这样复测。

```sh
python3 -B tools/test_mobile_aar_device.py --device "$SERIAL" --return-via host \
  --expect 'CORECHECK LAB rendered frame=309 errors=0'
```

手动验收时点 **启动游戏**，首次进入约 7 秒后应看到持续播放的特效和顶部 PASS。按 Home 并从桌面重开应继续显示特效。再用系统返回键回到宿主，点 **启动游戏** 应能重新进入。

### 初版验证范围

| 环境 | 本次结果 |
|---|---|
| Redmi Note 9 Pro，Android 10，Adreno 618 | 内置场景两轮各通过 50 次切场，第 309 帧报告 0 个错误。Vulkan 输出、SurfaceFlinger 图层和活动缓冲区均为 2400×1080。MIUI 限制 ADB 模拟按键，使用宿主 Activity 栈返回。两轮均记录到 SDL 主函数结束，宿主和播放进程号保持不变 |
| Android 15 arm64 模拟器 | 两版宿主各完成两轮启动与正常退出，每组的宿主和播放进程号保持不变。内置场景两轮各通过 50 次切场，另测一次 Home 恢复。通用库读取宿主提供的五子棋，触控落子后 AI 应手 |

验证中发现 SDL 会在销毁 Activity 时唤醒暂停的事件循环，退出事件后仍会收到前台事件。原先的实现会在已失效的窗口上重建 Vulkan 表面，导致播放进程崩溃。现在退出优先，正常回前台仍重建表面。设备测试同时检查退出日志和进程号，避免只看到宿主页就误判通过。

Redmi 上 SDL 2.32.10 在 `Finished main function` 后还会输出 `SDLActivity thread ends (error=EGL not initialized)`。该行来自 SDL 清理时读取的最后一条错误信息。此提示在 Vulkan 的正常退出流程也能观察到。重入失败的直接证据是创建窗口阶段报告的单窗口限制。
