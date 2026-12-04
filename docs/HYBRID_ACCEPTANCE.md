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

## 2026-12-04 本机结果

Apple M4 Max 上，三个场景乘以五条路径共 15 格验收通过。四个桌面后端均通过全场景 selftest。测试程序统计 315 项、6,391 个断言、0 失败；9 次跳过来自后端专属测试与不支持原生内联查询的设备。PBR、Features、Hybrid 和两个游戏的跨后端对照均为 MATCH。另对四个桌面后端的三个场景启动真实窗口，定向截取引擎窗口复核呈现。

| 场景 | 中央区域对 Metal 的最大平均 RGB 绝对误差（0–255） | 额外观察 |
|---|---:|---|
| Hybrid | 0.0124 以下 | Metal 运行原生相交，GL 4.1 运行片元查询。其余本机路径运行 BVH 计算查询 |
| Flappy Bird | 0.257 以下 | 两个 WebGPU 版本均加载游戏包。浏览器收到空格后进入 Playing |
| 五子棋 | 0.0005 以下 | 浏览器点击后出现一黑一白，步数变为 2，回到玩家回合 |

在浏览器逐个关闭阴影、AO、反射、漫反射 GI、降噪，中央区域的平均 RGB 绝对变化依次为 0.2623、0.4872、0.8862、2.8181、1.3576（0–255）。这些数值是固定相机画面的对照结果。使用 TTADK 的 `llmbox/gpt-6.1-sol` 复核五路径合图与浏览器输入前后图。第一轮发现的浏览器底部叠字已修复并复验。
