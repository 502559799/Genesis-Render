# macOS 多后端验收

本机入口同时检查 OpenGL、Vulkan/MoltenVK、Metal、桌面 WebGPU 和浏览器 WebGPU。需要 CMake、Ninja、SDL2、Vulkan SDK/MoltenVK、wgpu-native、Emscripten（含 emdawnwebgpu）、Node.js、Chrome 和带 Pillow 的 Python。构建时可使用提交的着色器。

```bash
export GENESIS_WGPU_ROOT=/path/to/wgpu-native
# 如果 emcc 未在 PATH 上，请按实际安装位置设置 EMSDK 或 source emsdk_env.sh。
bash scripts/verify_macos.sh build-macos build-macos/acceptance build-web
```

在已解锁的 macOS 图形会话中运行，并允许终端截取窗口。默认 Chrome 路径为标准应用安装目录。其他 Chromium 浏览器可用 `CHROME` 指定可执行文件。浏览器测试运行短时本地 HTTP 服务，使用临时浏览器配置文件和 CDP 管道。

- `all-tests.log` 包含 CPU、四后端 GPU 测试、逐项开关和 PBR、Features、Hybrid、Flappy、Gomoku 的跨后端像素比较。
- 每个桌面后端执行引擎全场景 selftest，再输出三个场景的 960×540 PNG，同时额外输出 Hybrid 对照模式和移动实例的画面。两个游戏经 `--package` 启动，检查日志中的游戏标识与配置入口。
- 最后实际打开四个桌面后端的三个窗口，只截取本次启动进程的窗口。去除标题栏后检查内容方差，并与相同场景的离屏图比较。窗口遮挡或无法截屏会使该项失败。单独复验可用 `python3 scripts/check_macos_windows.py build-macos/bin/genesis_demo build-macos/acceptance`。仅运行离屏与浏览器测试时可设 `GENESIS_SKIP_WINDOW_CAPTURE=1`。
- 浏览器验收在实际 canvas 上运行同样三个场景，发送空格和落子输入，捕获输入前后，并对同一相机逐一关闭阴影、AO、反射、GI 和降噪。引擎错误、GPU validation error、场景加载失败或帧数不足都会令验收失败。
- 像素检查将画面中部 `(80,110)–(880,490)` 与 Metal 参考图比较，排除后端名称、计时等 HUD 文字，并验证游戏输入与每个效果开关改变输出。人工复核应检查全帧方向、物体轮廓、阴影、文字和游戏布局。
- `package-validation.log` 对应包配置与坏包测试，`bake.log` 对应真实 GLB 的 AS 烘焙往返验证。

## 交互启动

```bash
build-macos/bin/genesis_demo --backend metal --scene hybrid_rt
build-macos/bin/genesis_demo --backend gl --package assets/packages/flappy_bird.gpkg
build-macos/bin/genesis_demo --backend vulkan --package assets/packages/gomoku.gpkg
build-macos/bin/genesis_demo --backend webgpu --scene hybrid_rt --disable-hybrid-effect gi
python3 -m http.server 8000 --bind 127.0.0.1 --directory build-web/bin
```

浏览器访问 `http://127.0.0.1:8000/genesis_demo.html?scene=hybrid_rt`。游戏入口可使用 `?args=--package%20/assets/packages/gomoku.gpkg` 或将文件名改为 `flappy_bird.gpkg`。Flappy 用空格或左键拍翼，五子棋左键落子，AI 应对弈一手。Hybrid editor 可独立切换效果、调整分辨率。桌面同一条命令可以替换 `--backend` 作窗口对照。

硬件与地域覆盖范围、原生加速结构及可移植路径见 [混合 RHI 架构](HYBRID_RHI_ARCHITECTURE.md)。

## 最终方案的本机结果

Apple M4 Max 上检查了 OpenGL 4.1、Vulkan/MoltenVK、Metal、桌面和浏览器 WebGPU。三个场景共 15 组，另有 10 组 Hybrid 光照对照和实例移动。四个桌面后端的全场景 selftest 均通过。测试程序报告 315 项，6,449 个断言，0 失败，9 次平台条件跳过。

| 场景或操作 | 本版五条路径对 Metal 的中央区域最大平均 RGB 绝对差（0–255，上界） |
|---|---:|
| Hybrid 默认画面 | 0.0192 |
| Hybrid 左光栅、右混合 | 0.0171 |
| Hybrid 左移中央实例 | 0.0195 |
| Flappy Bird | 0.50 |
| 五子棋 | 0.0002 |

两个游戏加载动态包，Metal 初始帧对 Areola 原版的全帧平均 RGB 差分别为 0.16 和 0.03。浏览器验证了拍翼、玩家落子、AI 回应和重开后棋盘恢复空盘。

在 960×540 下，浏览器逐项关闭阴影、AO、反射、GI、降噪，中央区域平均 RGB 变化分别为 1.1344、0.8791、5.6162、1.0777、0.3207。桌面 GPU 测试还移动和非均匀缩放一个实例，确认 TLAS 修订号递增、BLAS 修订号和顶点缓冲保持稳定，并检查直接光照未变的像素中出现二次光线结果变化。本机 Metal 走硬件相交，MoltenVK 和两条 WebGPU 路径走 GPU 计算 BVH，OpenGL 4.1 走片元 BVH。

    ./build/bin/genesis_demo --backend metal --scene hybrid_rt
    ./build/bin/genesis_demo --backend metal --scene hybrid_rt --hybrid-compare
    ./build/bin/genesis_demo --backend metal --scene hybrid_rt --hybrid-center-x -0.7

交互启动或从 Scene 菜单切入 Hybrid 时，右侧会打开 **Hybrid editor**。关闭后可从 **Windows → Hybrid editor** 恢复。F1 可切换整套 UI 的可见性。验收脚本使用 `--no-ui` 拍摄纯场景图。浏览器验收还会点击对照开关，把面板外的照明结果与命令行对照图比较。编辑面板可以切换比较模式和独立效果，并横向拖动中央球观察影子和邻球倒影。浏览器同样支持上述参数，可通过页面查询参数 args 传入。

四个桌面后端各自通过了三个实际窗口的内容对比，共 12 个。桌面 WebGPU 在锁屏时报告 Occluded 并暂停提交，解锁后重新启动的三个场景均通过窗口验收。
