# P3-3 网页游戏发布与 Mac 验收

交付物是可放到 HTTPS 静态站点的目录，不会上传工程，也不需要服务器运行引擎。网页用 Emscripten 编译的 `GenesisWebPlayer` 加载 `.gpkg`，沿用原生 Player 的场景、物理、Lua、GameUI 和渲染路径。网页脚本负责启动、下载、输入区域和浏览器存储，不实现游戏规则。

## 从 Game Center 验收

1. 在仓库根目录执行以下命令。已有新版 Editor 和 Web Player 时只需最后一行。需安装并激活 emsdk（本机测试为 Emscripten 7.0.0，默认查找 `~/emsdk`）、Python 3.9+、CMake 和桌面构建依赖；首次构建可能需要下载 SDL2、zlib 和 emdawnwebgpu。

   ```sh
   bash scripts/build_web_player.sh
   cmake --build build --target GenesisEditor -j8
   ./build/bin/genesis_editor --backend metal --workspace center
   ```

2. 选择已保存的 **Signal Rush**。没有时在 `AI Game Studio → Local templates` 选它，`Create & Play` 后回到 `Game Center`。工程卡片导出磁盘版本；在 `Packages` 筛选下选择独立包则使用包内快照。未保存、正在生成或已有导出任务时先结束当前操作。
3. 点 `Export Web...`（窄卡片为 `Web...`），接受 `~/GenesisExports/<游戏名-路径标识>/web` 或指定工程外的空目录绝对路径，点 `Export Web`。可替换先前的 Genesis Web 站点；目录中有其他文件时请换新目录。导出过程不安装设备、不调用模型。
4. 点 `Preview in browser`。默认浏览器应直接进入游戏，没有选包遮罩。若默认浏览器不支持 WebGPU，在新版 Chrome 打开 `http://127.0.0.1:8080/`。缩放窗口或改成竖长窗口，画面应等比居中。点击 `START`，按亮块上的数字键或点击亮块，验证分数增加。故意点错三次，结算后刷新，再玩一局检查最高分。
5. 点 `Stop preview` 释放端口。换成 3D Arcade 的独立包导出，按空格跳跃，A/D 移动。若端口被占用，使用下方 CLI 更换端口。关闭编辑器也会停止它启动的服务；关闭网页标签不等于停止服务。

## CLI、MCP 和静态部署

```sh
python3 -B tools/genesis_cli.py export-web "/path/to/project" -o /tmp/genesis-site
python3 -B tools/genesis_cli.py preview-web /tmp/genesis-site --port 8090 --open-browser
# Ctrl+C 后可用独立包重新导出。serve.sh 不依赖引擎源码。
python3 -B tools/genesis_cli.py export-web "/path/to/game.gpkg" -o /tmp/genesis-site
sh /tmp/genesis-site/serve.sh 8090
```

- Editor 和 CLI 默认使用 `build-web/bin`。CLI 另可指定 `--runtime-dir`、`--width`、`--height`。MCP 的 `genesis_export_web` 接受 `target`、`out_dir` 和可选宽高。工程或包内清单提供窗口尺寸和标题；没有尺寸时用 960×540。每边允许 1–8192 像素，实际可用尺寸还取决于浏览器内存与显卡。CSS 等比缩放不改变游戏坐标。
- 部署文件为 `index.html`、`game.gpkg`、`genesis_web_player.js`、`genesis_web_player.wasm` 和 `genesis_web_player.data`。保持相对路径，使用 HTTPS，`.wasm` 类型为 `application/wasm`，`.data` 和 `.gpkg` 可用 `application/octet-stream`。同名更新需使旧缓存失效。`serve.sh` 仅供本机预览，不能双击 `index.html` 试玩。发布前确认包内内容可公开，浏览器会下载完整包。
- 改游戏无需重新编译；修改引擎、Player 或 `web/player_shell.html` 后需重建运行时。导出前检查运行时、包目录、CRC、入口场景和部分不支持的组件，失败不以说明页冒充成功。导出成功不等于所有玩法都已在浏览器验证。
- 当前支持 Lua 和引擎内置运行包，不包含 V8、原生摄像头或 FFmpeg。启用 `camera_capture` 的游戏（如真人吹蜡烛）不能原样发布。视频只显示显式指定的包内海报，不会播放。脚本动态加载的资源、字体覆盖和设备差异仍需实际试玩。浏览器可能要求首次交互后才允许音频。
- 存档使用 IndexedDB，按浏览器来源（含端口）及游戏存档命名空间区分；同源同命名空间的包共享记录。禁用浏览器存储时只保留本次页面会话。无清单的旧包不保证存档持久化。

## 回归入口

```sh
python3 -B tools/test_web_export.py
python3 -B tools/test_stage5_web_and_bench.py
# 使用装有 Playwright 的 Python 和本机 Chrome；--editor 让原生 Editor 创建工程和独立包。
python3 -B tools/test_web_player.py --editor build/bin/genesis_editor \
  2d_reflex 2d_memory 2d_ui_card 2d_platformer 2d_arcade 2d_top_down 3d_physics_arcade
```

最后一项使用隔离的 Chrome 环境和本机临时端口。检查加载、连续帧、字体、脚本错误、横竖屏和缺包 404；在 Signal Rush 额外检查真实鼠标与键盘、得分、失败和刷新读档。读取快照时才请求 Player 在帧边界执行检查，不逐帧序列化场景。
