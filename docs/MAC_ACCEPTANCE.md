# macOS 本地完整测试验收手册（v6：FrameGraph / PBR 扩展 / Tracy / WebGPU + 浏览器）

本手册适用于 Apple Silicon（arm64）与 Intel（x86_64）Mac。命令在仓库根目录
`Genesis-Render/`（即 `build.sh`、`CMakeLists.txt` 所在目录）执行。

> 说明：Linux 容器已对 GL/Vulkan/wgpu-native/Emscripten 做过自动化与无头浏览器验证；
> **Metal、macOS 原生窗口与真机 Chrome 的最终画面需要在 Mac 上按本手册复跑确认**。
> 所有 shader 的 MSL 产物已在主机构建期由 spirv-cross 重新生成并提交，正常无需在 Mac 重新生成。

---

## 0. 把全量补丁放到 Mac 并应用

补丁文件：`Genesis-Render-v6-full.patch`（约 3 MB，195 个文件，含二进制资源与脚本可执行位）。
请用 **scp / AirDrop / U 盘** 以二进制方式拷贝，不要用聊天窗口复制文本（会改换行/损坏二进制段）。

仓库基线提交应为 `338a4ad`：

```bash
cd /path/to/Genesis-Render
git rev-parse --short HEAD          # 期望 338a4ad（或其之后的同一份原始代码）
# 压缩包自带的 build/ 是另一台机器(含 Linux 容器)的 CMake 缓存与二进制，务必清掉：
rm -rf build build_linux build-web

cp /path/to/Genesis-Render-v6-full.patch .
git apply --binary --check -p1 Genesis-Render-v6-full.patch && echo CHECK_OK
git apply --binary -p1 Genesis-Render-v6-full.patch && echo APPLY_OK
# 若提示脚本无执行权限（git 通常已保留 100755 模式）：
chmod +x build.sh scripts/*.sh
```

> 补丁路径前缀是 `a/ b/`，必须在**仓库根目录**用 `git apply`（含 GIT binary 段，不要用系统 `patch`）。
> 若你的目录不是 git 仓库：`git init . && git add -A && git -c user.email=a@b -c user.name=a commit -m base` 后再 apply。

---

## 1. 安装基础依赖

```bash
xcode-select --install
brew update
brew install cmake ninja pkg-config sdl2 glfw freetype python3
```

可选 —— **Vulkan 后端（在 macOS 上经 MoltenVK）**。二选一：

```bash
# 方式 A：LunarG 完整 SDK（含 MoltenVK、validation layers、glslang、spirv-cross）
brew install --cask vulkan-sdk
# 安装后按提示 source 环境，例如：
source "$HOME/VulkanSDK/"*/setup-env.sh 2>/dev/null || true

# 方式 B：仅运行/编译期需要的 loader + MoltenVK
brew install molten-vk vulkan-headers vulkan-loader
```

> 不装 Vulkan SDK 也不影响 Metal / OpenGL / WebGPU(wgpu-native→Metal) / 浏览器目标；
> CMake 找不到 Vulkan 时会自动关闭该后端并只给一条 WARNING。

磁盘预留：Xcode + Homebrew 依赖约 3–6 GB；emsdk 约 1 GB；可选 Dawn 源码构建额外 5–10 GB。

---

## 2. 推荐：一次构建“全后端 + Tracy”原生 Demo/测试

```bash
./scripts/fetch_webgpu.sh          # 自动识别 macos-{aarch64,x86_64}，装到 ../deps/wgpu-native
./build.sh --webgpu --tracy --test
```

`build.sh` 使用 `build/` 目录，默认在 macOS 开启 **Metal** 与 **OpenGL 4.1**，
检测到 Vulkan SDK 时开启 **Vulkan(MoltenVK)**，`--webgpu` 接入 `../deps/wgpu-native`
（macOS 上其内部走 **Metal**），`--tracy` 编入 Tracy 0.14.1 客户端，`--test` 构建后自动跑测试。

若组合选项在你的环境配置失败，用下面的隔离目录分别构建（等价、最易排错）：

```bash
# 三后端（Metal/GL/Vulkan）
cmake -S . -B build-native -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-native -j"$(sysctl -n hw.ncpu)"

# 追加 WebGPU(wgpu-native) + Tracy
cmake -S . -B build-wgpu -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DGENESIS_BACKEND_WEBGPU=ON -DGENESIS_WGPU_ROOT="$PWD/../deps/wgpu-native" \
  -DGENESIS_ENABLE_TRACY=ON
cmake --build build-wgpu -j"$(sysctl -n hw.ncpu)"
```

产物：`build/bin/genesis_demo`、`build/bin/genesis_tests`（隔离目录则在对应 `build-*/bin`）。

### macOS 动态库排错

- 若运行报 `dyld: Library not loaded: @rpath/libwgpu_native.dylib`：
  ```bash
  export DYLD_LIBRARY_PATH="$PWD/../deps/wgpu-native/lib:$DYLD_LIBRARY_PATH"
  ```
  （CMake 已给构建树写入 rpath，通常无需手动设置。）
- 浏览器/curl 下载一般不带隔离属性；若 Gatekeeper 拦截未签名 dylib：
  `xattr -dr com.apple.quarantine "$PWD/../deps/wgpu-native"`，或在
  “系统设置 → 隐私与安全性”点“仍要允许”。

---

## 3. 自动化测试（每个后端分别验收）

测试器默认遍历所有已编译后端并做跨后端比对；也可显式指定。**验收标准：`RESULT: PASS`、`tests failed : 0`、进程退出码 0**
（checks 总数随后端数量/分辨率变化，不必与 Linux 的 78300 完全一致；跨后端像素阈值为均值 < 3/255）。

```bash
B=./build/bin/genesis_tests
$B --no-window                       # 纯 CPU（ECS/材质/UBO/打包/物理等）
$B --backend metal                   # Apple 原生
$B --backend gl                      # OpenGL 4.1（已废弃但可用）
$B --backend vulkan                  # 仅在装了 MoltenVK/VulkanSDK 且构建含 VK 时
$B --backend webgpu                  # wgpu-native on Metal（需 --webgpu 构建）
```

重点新增测试（可加 `--filter` 单独跑）：

```bash
$B --backend metal  --filter framegraph     # FrameGraph 裁剪/池化/重建/离屏捕获（6 组）
$B --backend webgpu --filter webgpu_rhi     # WebGPU 立方体贴图/分层回读/IBL 烘焙
$B --backend metal  --filter pbr            # Cook-Torrance / 光照 / IBL
```

> 若 Metal 出现新 shader 的 MSL 编译问题，可用官方 SDK 工具重新生成三端产物后再构建：
> `./build.sh --shaders`（需要 `glslangValidator` 与 `spirv-cross`；`brew install spirv-cross glslang`）。
> 正常情况下仓库已提交生成结果，无需此步。

---

## 4. 新功能手工验收清单（Demo UI）

统一启动器：`./build/bin/genesis_demo --backend <metal|gl|vulkan|webgpu> [其它参数]`。
建议先用 **metal** 走查全部渲染特性，再用 **webgpu** 验证第四后端。

| # | 功能 | 启动 / 操作 | 预期 |
|---|---|---|---|
| 1 | **FrameGraph 动态管线场景** | `--scene framegraph` | 4 个材质球（金/Subsurface 蜡质/Cloth 绒面/Unlit 自发光）+ 箱体 + 地面，阴影/SSAO/Bloom/tonemap 正常 |
| 2 | FrameGraph Lab | 菜单 **Windows → FrameGraph / PBR lab** | 勾选 Shadows / SSAO / Bloom 画面实时变化；Pass 表显示 live/culled、raster/callback、每 pass CPU ms；资源表显示 external/transient 与 pool slot、生命周期；“Copy DOT”可复制 GraphViz 图 |
| 3 | 动态阴影 | 在 lab 开关 **Dynamic shadows**，调 PCF radius/bias/strength | 箱体/球在地面有柔和阴影，边缘无明显痤疮/悬浮（可配合太阳角度） |
| 4 | SSAO | 开关 **SSAO**，调 radius/bias/intensity/power | 接触缝隙出现环境遮蔽，关闭后消失；无明显全屏噪点/黑边 |
| 5 | Bloom | 开关 **Bloom**，调 threshold/knee/intensity/blur | 自发光球与高亮处有辉光，阈值变化正确 |
| 6 | 材质模型 | 同场景点选球 → **Material editor**，改 shading=`subsurface/cloth/unlit/lit` 与 `Subsurface/Sheen` 参数 | 蜡质透光、绒面 sheen 高光、Unlit 不受光，实时生效 |
| 7 | 色调映射/色彩 | Render settings 切 ACES/Reinhard/None、调 exposure/gamma/saturation/vignette | HDR→LDR 曲线与暗角正确，无过曝断层 |
| 8 | 截帧/录帧 | Profiler 面板 **Save one screenshot / Capture 30/120 frames**；或 CLI `--screenshot a.png --frames 6`、`--record frames/` | 生成 PNG（录帧为 `frame_00000.png…`），画面方向正确、非全黑 |
| 9 | 引擎自检 | `./build/bin/genesis_demo --backend metal --headless --selftest` | 遍历全部 14 个场景与所有面板，结尾 `done: 0 error(s)`，退出码 0 |
| 10 | 四后端一致性 | 同一 `--scene framegraph` 分别用 metal/gl/vulkan/webgpu 启动 | 构图、材质、后处理一致（允许 MoltenVK/GL 驱动级微小差异） |

命令行等价示例：

```bash
./build/bin/genesis_demo --backend metal  --scene framegraph
./build/bin/genesis_demo --backend gl     --scene webgpu      # 同一 GLB+材质展示场景走 GL
./build/bin/genesis_demo --backend vulkan --scene framegraph  # MoltenVK
./build-wgpu/bin/genesis_demo --backend webgpu --scene framegraph
./build/bin/genesis_demo --backend metal --headless --no-ui --scene framegraph \
    --frames 8 --width 1280 --height 800 --screenshot /tmp/fg_mac_metal.png
```

---

## 5. Tracy 0.14.1 性能分析（macOS）

引擎客户端固定为 **Tracy 0.14.1**。Homebrew 当前的 `tracy` formula 可能是更新的 0.15，
协议版本不一致会连不上；**请用同版本 GUI**（从匹配 tag 构建，约几分钟）：

```bash
brew install glfw freetype
git clone --depth 1 --branch v0.14.1 --recursive https://github.com/wolfpld/tracy /tmp/tracy014
cmake -S /tmp/tracy014/profiler -B /tmp/tracy014/profiler/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build /tmp/tracy014/profiler/build -j"$(sysctl -n hw.ncpu)"
find /tmp/tracy014/profiler/build -name 'tracy-profiler*' -maxdepth 3 -type f   # 找到可执行/.app
```

运行被分析的 Demo（已含 `--tracy` 的构建；或隔离目录加 `-DGENESIS_ENABLE_TRACY=ON`）：

```bash
# 若第 2 节用了组合构建：
./build/bin/genesis_demo --backend metal --scene framegraph
# 隔离 Tracy 构建示例：
cmake -S . -B build-tracy -G Ninja -DGENESIS_ENABLE_TRACY=ON -DGENESIS_BACKEND_WEBGPU=ON \
      -DGENESIS_WGPU_ROOT="$PWD/../deps/wgpu-native"
cmake --build build-tracy -j"$(sysctl -n hw.ncpu)"
./build-tracy/bin/genesis_demo --backend metal --scene framegraph
```

打开 `tracy-profiler` → **Connect**（默认 8086）。应看到：

- 主线程帧标记（`FrameMark`）、`Engine::tick` 各阶段（Input / UI / beginFrame / ECS / Render / endFrame）；
- 每个 ECS 子系统的动态 zone（`ECS::PhysicsSystem`、`ECS::ScriptSystem`、`RenderSystem::sync…`）；
- `FrameGraph::compile/execute` 与每个 `FG pass: <name>`（shadow/ssao/bloom/composite…）；
- 帧时/FPS/draw call/pass 数 plot 与截图消息。

无 GUI 时可用同版本 `tracy-capture` 落盘：构建 `/tmp/tracy014/capture`（其 `build/unix` 内有 Makefile），
`./tracy-capture -o mac.tracy -s 10` 采集 10 秒，再用 profiler 打开。
引擎内 **Windows → Profiler / Tracy** 面板也可直接截单帧或连续 30/120 张 PNG。

---

## 6. Emscripten 浏览器 Demo（macOS 本机 Chrome 真机 GPU 验收）

Linux 无头 SwiftShader 已验证“设备创建 + 出帧 + 26 帧存活”，但无头合成层曾出现整帧水平镜像的
**截图器问题**；请在 Mac 的真实 Chrome/Edge（Metal GPU）上做最终目检——正常应方向正确。

```bash
# 1) 安装 emsdk（Apple Silicon 会装 arm64 原生 emcc）
cd ~ && git clone https://github.com/emscripten-core/emsdk.git && cd emsdk
./emsdk install latest && ./emsdk activate latest
source ./emsdk_env.sh
cd /path/to/Genesis-Render

# 2) 一键 stage 资产 + emcmake 配置 + 链接（产物 build-web/bin/）
./scripts/build_web.sh

# 3) 本地静态服务（localhost 是 WebGPU 要求的安全上下文）
cd build-web/bin && python3 -m http.server 8080
# Chrome/Edge 打开：
#   http://localhost:8080/genesis_demo.html?scene=webgpu
#   http://localhost:8080/genesis_demo.html?scene=framegraph&noui=1
```

预期：loading 消失 → 黄色小鸭 GLB、4 个材质球、地面与 ImGui 面板（除非 `noui=1`）；
底部 HUD 显示 `WebGPU`；Scene 菜单可切到 FrameGraph 场景并打开 lab。
浏览器 F12 console 允许少量首帧 surface resize 的非致命 warning，但**不应有**
`Aborted()`、WGSL/pipeline/device error 或未捕获 Promise 异常导致的黑屏。

> 浏览器目标只编译 WebGPU 后端（emdawnwebgpu port），不含 V8/FFmpeg/桌面 Vulkan；
> Lua 脚本与核心渲染/FrameGraph 都在 WASM 内。首次加载 `.data`（约 9–13 MB）需经 HTTP 取，
> 不要用 `file://` 直接双击打开（MEMFS/fetch 与 WebGPU 安全上下文会失败）。

---

## 7. Dawn 原生后端（可选，与 wgpu-native 二选一）

`scripts/fetch_dawn.sh` 从源码构建 Dawn（Tint + 依赖，Apple Silicon 上通常 20–50 分钟，
需稳定网络）。Dawn 在 macOS 上走 Metal，是一等后端：

```bash
./scripts/fetch_dawn.sh
cmake -S . -B build-dawn -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DGENESIS_BACKEND_WEBGPU=ON -DGENESIS_WEBGPU_DAWN=ON \
  -DGENESIS_DAWN_ROOT="$PWD/../deps/dawn-install"
cmake --build build-dawn -j"$(sysctl -n hw.ncpu)"
./build-dawn/bin/genesis_demo --backend webgpu --scene webgpu
```

说明：同一套 `rhi/webgpu` 源码用 `GS_WGPU_DAWN / GS_WGPU_NATIVE / __EMSCRIPTEN__` 隔离厂商差异；
push constant 在 Dawn/浏览器走 group3 动态 UBO（不依赖 wgpu 的 Immediates 扩展）。
若 Dawn 全量构建受网络限制，可先用第 2 节的 **wgpu-native（macOS/Metal）** 验收同一套
`webgpu.h` RHI 代码——Linux 上该目标已通过 96/0 测试。

---

## 8. 验收通过标准（建议逐项打勾）

- [ ] `git apply --check` 与正式 apply 成功，`git rev-parse HEAD=338a4ad`
- [ ] `./build.sh`（或隔离 cmake）在 macOS 配置+编译链接 0 error（Metal/GL，可选 VK/WebGPU/Tracy）
- [ ] `genesis_tests` 各后端 `RESULT: PASS / failed 0`，含 `framegraph`、`webgpu_rhi` filter
- [ ] `--scene framegraph` 在 **metal** 与 **webgpu** 后端均正常；SSAO/Bloom/阴影开关有可见变化
- [ ] Lit/Subsurface/Cloth/Unlit 四球与材质编辑器实时生效
- [ ] Profiler 能被 Tracy 0.14.1 GUI 连接并看到 `FG pass:*` / `ECS::*` zone；PNG 截帧可打开且方向正确
- [ ] `scripts/build_web.sh` 产出 html/js/wasm/data，桌面 Chrome 打开可交互、方向正确、无致命 console 错误
- [ ] （可选）Dawn 原生构建运行，或记录其构建时长/网络问题

## 9. 已知平台差异（如实说明）

- 本批代码在 Linux 容器完成 GL/Vulkan(lavapipe)/wgpu-native(lavapipe)/无头 Chromium(SwiftShader)
  的自动化验证；**Metal 着色器运行时编译、macOS 原生窗口 present、真机 Chrome 画面朝向需在 Mac 上最终确认**。
  MSL 已由 spirv-cross 离线生成；若驱动侧 MSL 版本差异，优先 `./build.sh --shaders` 用 macOS VulkanSDK 重生成。
- macOS 的 OpenGL 为 4.1 废弃实现，属预期；性能分析以 Metal/wgpu-native 为准。
- 若 wgpu-native dylib 被 Gatekeeper 拦截，见第 2 节 `xattr` / `DYLD_LIBRARY_PATH`。
- 浏览器版为单线程 Asyncify（无需 COOP/COEP）；如后续开启 pthreads，需要 COOP/COEP 响应头。
