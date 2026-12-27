# M2-5 移动 Player 的模块裁剪、包体、内存与启动

## 选择导出方式

在 **Game Center → Export mobile...** 选择 Android 或 iOS。**Auto trim unused modules** 默认关闭。构建后查看输出中的成品大小、原生代码大小和省略的模块。画质、分辨率、性能日志和模块裁剪互相独立。

- 游戏内容都打在一个固定的 `.gpkg` 中，可以开启自动裁剪。更换内容后重新导出。工程目录和现有包都适用。
- 要加载包外素材、下载关卡或使用自行扩展的资源来源时，保留默认 Full。扫描无法预测包外资产。直接用 CMake 构建也默认保留全部模块。
- 同一套场景、组件、Lua 和包格式继续通用。裁剪只影响随包编译的移动 Player，不改写源资产，不改变桌面、Editor 或浏览器的解码器集合。已有的移动媒体适配仍按 [P3-5](P35_MOBILE_MEDIA.md) 执行。

无需 SDK 即可预检。在仓库根目录执行以下命令。第一条保留全部可选模块，第二条会保留内置玩法，省略三个解码模块。

```sh
python3 -B tools/genesis_cli.py export-mobile assets/packages/gomoku.gpkg --platform android --check-only
python3 -B tools/genesis_cli.py export-mobile assets/packages/gomoku.gpkg --platform android --modules auto --check-only
```

按 [P3-1](P31_MOBILE.md) 准备工具链，再用同一游戏分别导出两版。命令只构建，不安装。需要诊断时两版都加 `--profile`，签名发布包保持关闭。将平台换为 `ios-simulator` 或 `ios` 时也更换输出目录。

```sh
python3 -B tools/genesis_cli.py export-mobile games/ion_overpass --platform android \
  --modules full --profile -o build/m25-review/full
python3 -B tools/genesis_cli.py export-mobile games/ion_overpass --platform android \
  --modules auto --profile -o build/m25-review/auto
```

`modules.kept` 和 `modules.removed` 仅列出以下四组可选模块。Auto 的 `required_by` 给出保留该模块的首条证据。数组为空不表示引擎、渲染器或 Lua 被移除。

| 模块 | 保留依据 |
|---|---|
| builtin | 清单为 `genesis.builtin_game`，保留内置小游戏运行逻辑 |
| draco | glTF / GLB 元数据使用 Draco 压缩 |
| meshopt | 检测到 EXT 或 KHR 的 Meshopt 压缩 |
| ktx2 | KTX2 扩展名、二进制标识、Basis 扩展或 MIME 提示。对 data URI 和 Meshopt 缓冲区保守保留，覆盖内嵌纹理 |

扫描覆盖全包，包括未在首场景引用的文件。无法解析的 glTF / GLB 会保留全部三个解码器。未知布局仍可能在加载时失败。导出器在临时副本上预检，并将裁剪清单绑定到移动包的 SHA-256。增量构建若拿到不同包会要求重新导出。切回 Full 会清空之前的裁剪配置。

`size_bytes.product` 是最终 APK、AAB、IPA 文件大小或 .app 内各文件的总字节数。`native` 是 Android 两个未压缩动态库或 iOS 主程序的字节数。`package` 与 `font` 是内嵌包和默认字体的原始文件大小。后三项不能直接相加推算压缩后的下载大小。Android Release 仅向 SDL Activity 导出 `SDL_main`，允许链接器移除不可达代码。iOS Release 移除不可达代码和本地符号。以上链接设置只用于独立移动 Player。

## 启动和内存

- Android 通过系统 AssetManager 读取 APK 内的包。对允许文件描述符访问的未压缩条目持有只读视图，压缩条目或直接访问失败时回退到流式复制和文件加载。iOS 直接打开应用包内文件。默认字体仍复制到可写目录。
- 首次启动解包。再次启动只复用与当前包文件列表、长度和逐文件 CRC32 均匹配的提取结果。校验缓冲为 64 KiB，仍需读取已有文件。缺失、多余、同长度损坏的文件、符号链接或未完成的提取会导致重建。存档独立于提取目录。并发隔离会话仍使用独立目录。
- iOS 为初始化和每一次主循环迭代分别设置自动释放池。临时 UIKit、Metal 对象在对应步骤结束时释放，仍被持有的 GPU 资源沿用原生命周期。
- 用 [profile-mobile](P32_MOBILE_PERFORMANCE.md) 解析包含启动阶段的单次进程日志。`summary.startup.boot_ms` 从 SDL main 开始计至启动 tick 结束，不含系统拉起时间和等待屏幕呈现的时间。`stage_ms` 为入口准备时间，`package_ms` 包括打开包、检查缓存或解包，`cache_hit` 为 1 表示复用了提取结果，`first_tick_ms` 为启动 tick。几个子项没有覆盖引擎初始化和场景加载的全部时间。

## 同输入对照

基线为 `5a86bb3`，使用 [M1-1](M11_REFERENCE.md) 的 character 场景，arm64 Release、开启诊断、沿用场景效果。三版的内嵌游戏包逐字节相同，均为 14,694,584 字节。三张 4096² 贴图和 mip 链未降采样，纹理缓存均报告 268,435,732 字节。下表单位为字节。Full 包含链接和启动优化。Auto 在 Full 基础上移除了这个场景不需要的四组模块。

| 产物 | 基线 | Full | Auto | Auto 相对基线 |
|---|---:|---:|---:|---:|
| Android 调试签名 APK | 21,402,288 | 20,370,096 | 20,009,648 | −6.51% |
| Android 未压缩原生库 | 16,118,488 | 12,499,736 | 11,766,496 | −27.00% |
| iOS 未签名 .app | 32,807,173 | 25,031,005 | 24,324,917 | −25.85% |
| iOS 主程序 | 17,354,040 | 9,577,872 | 8,871,784 | −48.88% |

本场景的大部分包体收益来自默认链接优化。单独打开 Auto，APK 再减少 360,448 字节，iOS .app 再减少 706,088 字节。实际结果随资产、SDK、工具链和签名变化。

### iPhone 14 真机，Metal

按基线、Auto 顺序使用独立的开发签名诊断应用，各全新安装一次并重启进程两次。首次运行在相同分辨率 2532×1170 取样，两版截图逐像素相同。每次读取四个约 2 秒的完整窗口。

| 指标 | 基线 | Auto |
|---|---:|---:|
| 首次启动 boot_ms | 1648.3 | 1308.1 |
| 两次进程重启 boot_ms | 768.4 / 745.0 | 741.6 / 711.0 |
| 每次运行约第 8 秒的物理内存中位数 | 831.11 MiB | 637.52 MiB |
| 三次短测平均提交帧率范围 | 58.97–60.08 | 59.95–60.04 |

Auto 的包处理依次为 30.98、7.42、8.03 ms，后两次命中缓存。首次管线创建也分别消耗 361.3 和 336.6 ms。冷启动各一次，驱动缓存与运行顺序会影响结果。整版对照不能把内存和启动差值全归因于模块裁剪。采样不代表瞬时峰值或长时间稳定性。

### Android 与模拟器

Redmi Note 9 Pro 的系统安装返回 `INSTALL_FAILED_USER_RESTRICTED`，已核实无残留诊断包。本轮没有 Android 真机耗时和 PSS 结论。

Android API 35 arm64 模拟器用 Vulkan 运行基线、Full、Auto 和强制压缩内嵌包的 Auto 副本，各首次启动和复启一次。八张 2220×1080 截图逐像素一致。Full 包处理为 38.55 / 6.30 ms，Auto 为 34.62 / 5.27 ms，压缩条目回退为 58.32 / 23.08 ms。三组新版的缓存标记均由 0 变为 1。未实测商店分发或签名 AAB、IPA。

iOS 18.1 模拟器复用一个构建目录，按 Auto 角色、Full 角色、Auto Texture Lab、Auto 五子棋、Auto glTF Import Lab 切换。核对 KTX2 四次准备成功，棋盘正常显示，原始模型、Draco 和 Meshopt 三个模型同时可见。重启角色场景时两版差异仅位于系统底部手势条。桌面四后端运行 `m25_mobile`、`p35_package`、`m13` 和 `m21` 专项。Web Player 完成编译，本轮未在浏览器运行。

## 人工验收

1. 用 Game Center 分别关闭和开启自动裁剪，导出同一游戏，核对移除列表和最终体积。对照包固定画质、分辨率与诊断开关。
2. 用同一构建目录再导出内置五子棋和含压缩模型或 KTX2 的游戏，确认模块随输入恢复。检查贴图、模型、HUD 和交互。
3. 用独立测试 ID，首次启动和结束进程再启动时各保留一份完整日志。确认缓存由未命中变为命中，存档保留。更新同名素材后再启动，确认旧内容未被复用。
