# macOS 多后端验收

本机入口同时检查 OpenGL、Vulkan/MoltenVK、Metal、桌面 WebGPU 和浏览器 WebGPU。需要 CMake、Ninja、SDL2、Vulkan SDK/MoltenVK、wgpu-native、Emscripten（含 emdawnwebgpu）、Node.js、Chrome 和带 Pillow 的 Python。构建时可使用提交的着色器。

```bash
export GENESIS_WGPU_ROOT=/path/to/wgpu-native
# 如果 emcc 未在 PATH 上，请按实际安装位置设置 EMSDK 或 source emsdk_env.sh。
bash scripts/verify_macos.sh build-macos build-macos/acceptance build-web
```

在可访问 GPU 的 macOS 登录会话运行。默认 Chrome 路径为标准应用安装目录。其他 Chromium 浏览器可用 `CHROME` 指定可执行文件。浏览器测试运行短时本地 HTTP 服务，使用临时浏览器配置文件和 CDP 管道。

- `all-tests.log` 包含 CPU、四后端 GPU 测试、逐项开关和 PBR、Features、Hybrid、Flappy、Gomoku 的跨后端像素比较。
- 每个桌面后端执行引擎全场景 selftest，再输出三个 960×540 PNG。两个游戏经 `--package` 启动，检查日志中的游戏标识与配置入口。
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

浏览器访问 `http://127.0.0.1:8000/genesis_demo.html?scene=hybrid_rt`。游戏入口可使用 `?args=--package%20/assets/packages/gomoku.gpkg` 或将文件名改为 `flappy_bird.gpkg`。Flappy 用空格或左键拍翼，五子棋左键落子，AI 应对弈一手。RT 面板可独立切换效果、调整分辨率。桌面同一条命令可以替换 `--backend` 作窗口对照。

硬件与地域覆盖范围、原生加速结构及可移植路径见 [混合 RHI 架构](HYBRID_RHI_ARCHITECTURE.md)。

## Areola 画面对照与本机结果

在 Apple M4 Max 上分别运行 Areola 原版和本版，按相同的 960×540 分辨率、Hybrid 初始相机、Flappy 待开始和五子棋空盘状态截取 Metal 画面。下表两列分别衡量美术还原程度与本版的后端一致性。误差均为 RGB 通道平均绝对差，量程为 0–255。

| 场景 | 本版对 Areola 原版，Metal 全帧 | 本版五条路径对 Metal，中央区域最大值 |
|---|---:|---:|
| Hybrid | 1.54 | 0.0235 |
| Flappy Bird | 0.16 | 0.483 |
| 五子棋 | 0.03 | 0.0002 |

Hybrid 以银球为中心，左侧橙球、右侧蓝球和后方绿盒共用灰色地面。右下角直接采样当前帧的法线附件。额外开启的一次漫反射 GI 使地面略亮，降噪按亮度差保留投影边缘。Flappy 沿用原版的太阳、云层、城市和圆形小鸟，开局后管道从右边进入。五子棋沿用木色棋盘、棋子高光和深蓝色侧栏，右侧重开按钮可点击。

三场景 × 五条路径全部通过。四个桌面后端均完成全场景 selftest，各自三个真实窗口也已逐一截取。测试程序报告 315 项、6,393 个断言、0 失败、9 次平台条件跳过。PBR、Features、Hybrid 和两个游戏的跨后端比较均为 MATCH。

Chrome 的浏览器 WebGPU 运行两个动态游戏包，实测拍翼、玩家落子、AI 回应，以及点击重开后棋盘像素恢复到初始状态。在 Hybrid 中依次关闭阴影、AO、反射、GI 和降噪，中央区域平均 RGB 变化分别为 1.3966、0.4761、1.7762、1.1087 和 0.1482。本机 Vulkan 通过 MoltenVK 的计算路径，Metal 使用硬件相交。
