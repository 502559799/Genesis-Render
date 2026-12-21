# P3-4 Android AAB 与 iOS IPA 签名导出

本阶段只生成本地文件，不安装、不上传，不注册开发者账号，也不替用户选择证书。**本地验签成功不代表商店审核或真机安装通过**。APK、iOS 模拟器和未签名 `.app` 仍走 [P3-1](P31_MOBILE.md)。

## Game Center 验收

1. 按 [移动工具链说明](P31_MOBILE.md#准备工具链) 配置好目标 SDK。Android 另需 JDK 17/21 和 Google bundletool，iOS 需完整 Xcode 和 Pillow。先准备下文对应的签名配置；只使用可信的工具、游戏和配置。密钥库、描述文件、签名配置和输出均放在游戏及资产目录之外，不提交 Git。
2. `cmake --build build --target GenesisEditor -j8`。从配置好环境的终端执行 `./build/bin/genesis_editor --backend metal --workspace center`，在已保存工程或 `.gpkg` 卡片上点 `Export mobile...`（窄卡片 `Mobile...`）。
3. 选择 `Android AAB (signed)` 或 `iOS IPA (signed)`。填写实际注册的 App ID、版本号（如 `1.2.3`）、递增的构建号、Signing 配置文件绝对路径。IPA 必须提供 1024×1024 PNG 图标，Android 可选。沿用原有画质、标题、构建缓存设置；签名模式不开放自动安装与性能采样。
4. `Build and sign...` → 核对来源、平台、ID、版本、配置和输出路径 → `Confirm build and sign`。可点 Back 返回，不签名。成功时显示 `Signature verified` 和文件路径。默认目录为 `~/GenesisExports/<游戏名-路径标识>/aab` 或 `ipa`；文件名为 `<应用ID>-<版本>-<构建号>.aab` 或 `.ipa`。只有打包及验签完成才替换同名产物。
5. 负例：将配置改为错误别名或不匹配的 Apple 身份，再导出同一版本。应显示错误，旧文件保持不变，不退回调试签名。不要在聊天、命令参数、工程文件或配置 JSON 中填密码。

## Android

例如 `~/GenesisSigning/android.local.json`（替换为实际绝对路径）：

```json
{
  "keystore": "/absolute/path/upload.p12",
  "alias": "upload",
  "bundletool": "/absolute/path/bundletool-all.jar"
}
```

`bundletool` 在 PATH 时可省略该字段。本机测试使用 `build-mobile/bundletool/1.18.3/libexec/bundletool-all.jar`，仅放在构建缓存中，不作为仓库依赖提交。上传密钥应妥善备份，不能使用 Genesis 的调试密钥。需保留同一应用原有的上传身份。

在 zsh 中设置密钥库口令；仅当私钥口令不同时另设 `GENESIS_ANDROID_KEY_PASSWORD`。Editor 须从同一终端启动。CLI 示例：

```sh
read -rs 'GENESIS_ANDROID_STORE_PASSWORD?Upload keystore password: '
export GENESIS_ANDROID_STORE_PASSWORD
python3 -B tools/genesis_cli.py export-mobile games/ion_overpass \
  --platform android --format aab --app-id com.example.ion \
  --version 1.2.3 --build-number 42 \
  --signing-config "$HOME/GenesisSigning/android.local.json" -o build/release/android
unset GENESIS_ANDROID_STORE_PASSWORD GENESIS_ANDROID_KEY_PASSWORD
```

在命令后追加 `--check-only` 可只检查游戏、配置、密钥库和别名，不执行签名。正式构建复用 arm64 Vulkan Player、SDL、字体和游戏包。`aapt2` 输出 protobuf 资源，bundletool 生成 base 模块，`jarsigner` 签名并严格验签，再用 `bundletool validate` 和包内文件比对确认内容。AAB 不是可直接安装的 APK。当前目标 API 35，上传前需核对商店最新 SDK、设备兼容与内容要求。

## iOS

在自己的 Mac 上运行 `security find-identity -v -p codesigning`，选取对应 Apple Distribution 身份的 40 位标识。私钥留在钥匙串中。使用与 App ID、团队、证书匹配且未过期的 iOS 分发描述文件。示例 `~/GenesisSigning/ios.local.json`：

```json
{
  "identity": "替换为分发身份的40位十六进制标识",
  "provisioning_profile": "/absolute/path/Game.mobileprovision"
}
```

```sh
python3 -B tools/genesis_cli.py export-mobile games/ion_overpass \
  --platform ios --format ipa --app-id com.example.ion \
  --icon "$HOME/GenesisSigning/AppIcon.png" --version 1.2.3 --build-number 42 \
  --signing-config "$HOME/GenesisSigning/ios.local.json" -o build/release/ios
```

建议先加 `--check-only`。预检核对描述文件、证书、团队、ID、平台、有效期和图标，不调用私钥签名。正式构建使用 arm64 真机 `.app`，`actool` 编译图标，写入版本与描述文件，限定应用签名权限，检查实际签名证书，归档成 `Payload/GenesisMobile.app`，解包后再次执行 `codesign --verify --strict` 并比对游戏包。预检的 `signature_verified` 为 `false`，实际成功导出才为 `true`。

此流程适用于基础 Player，不自动申请推送、iCloud 等额外权限。Ad Hoc 只能在描述文件允许的设备上分发，App Store 包不能当普通侧载包使用。分发前仍应使用 Apple 工具检查对应渠道的签名、隐私清单和商店元数据。

## 不使用正式密钥的测试

```sh
python3 -B tools/test_mobile_release.py -v
python3 -B tools/genesis_cli.py pack games/ion_overpass -o build/p34/check.gpkg
python3 -B tools/genesis_cli.py export-mobile build/p34/check.gpkg \
  --platform ios --app-id org.genesis.releasecheck -o build/p34/unsigned-ios
python3 -B tools/test_mobile_release_native.py build/p34/check.gpkg \
  --ios-app build/p34/unsigned-ios/GenesisMobile.app
export PATH="/Applications/Android Studio.app/Contents/jbr/Contents/Home/bin:$PATH"
python3 -B tools/test_mobile_release_native.py build/p34/check.gpkg \
  --bundletool build-mobile/bundletool/1.18.3/libexec/bundletool-all.jar
```

本机使用 Signal Rush 的 `.gpkg` 实测：带图标及无图标的 AAB 都通过临时密钥签名、严格验签、反向生成 universal APK 和载荷比对；错误口令不会覆盖旧文件。测试密钥随临时目录删除，测试 AAB 不用于发布。iOS 已通过真机编译、图标编译、本地临时签名和 IPA 归档解包验签；此处的 `codesign -s -` 不等于 Apple Ad Hoc 分发，测试归档不保留。**尚未使用用户的 Apple Distribution 身份完成正式签名，未向任何商店上传。**
