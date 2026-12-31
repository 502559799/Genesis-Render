# Genesis Render 能力与架构评审

评审基于 `feature/ai-game-studio` 的 `a394d72`。基线记录保留了当时的缺陷和测试结果。随后按用户要求优先处理[核心稳定性修复](#核心稳定性修复与验收)，并于 12 月 29 日补测 Android 真机。M4 的 SDK 和宿主集成按[升级路线](ENGINE_UPGRADE_ROADMAP.md)单独验收。

## 结论与适用场景

**Genesis 已能独立支撑小型交互作品的制作、编辑、打包和回归。** 最有价值的组合是可编辑的原生场景、AI 辅助修改、独立 Player 试玩和多后端画面对比。渲染器拥有较完整的现代实时渲染能力。通用游戏生产还受场景正确性、扩展机制、平台覆盖和持续验证约束。

| 项目类型 | 当前判断 | 决定选型的因素 |
|---|---|---|
| 桌面交互特效、3D 商品展示、短流程小游戏 | 适合试点 | 可直接编辑材质与粒子，追踪实际渲染路径，回放独立包。摄像头互动需选支持的平台 |
| AI 生成后要由人继续编辑的玩法原型 | 最值得投入 | 场景组件、对象版本检查、撤销、试玩输入与包回放可以串起来。仍需用真实需求统计修改成功率 |
| Web 首次访问或弱网小游戏 | 取决于下载预算和浏览器 | 当前 Web Player 要求 WebGPU。四个样例的压缩站点比 Three.js 大 3.80–3.88 MiB |
| 长期运营的联网游戏、大世界、嵌入多个原生视图 | 尚缺交付依据 | 桌面双人同步、分块地形和单实例 Player 分别可用。公网服务、大规模持续负载、多实例隔离仍要单独验证 |

## 核心稳定性修复与验收

本轮在同一个 World 内验证场景切换，桌面、Web 和 Android 真机复测通过，已验收。

| 修复 | 验收依据 |
|---|---|
| [运行时层级](../src/genesis/ecs/ecs.hpp#L357)与编辑器共用成环判断。拒绝自挂、挂到后代和失效句柄，保留原有父子顺序与层级版本 | [ECS 用例](../tests/test_cpu.cpp#L216)覆盖 600 层父链、合法换父、重复设置、解除关系和删除子树。[Lua 用例](../tests/test_script_scene_cleanup.cpp#L11)覆盖反射与数字 ID 两条改父路径 |
| [场景加载](../src/genesis/scene/scene_loader.cpp#L1319)和[编辑器](../editor/bridge/scene_io_bridge.cpp#L626)在预检通过后才替换当前场景。保存文件前也检查按名称解析是否会成环 | [场景往返测试](../tests/test_ui_and_prefab.cpp#L147)覆盖拒绝循环引用、延迟切场失败、前向引用、追加加载、重名导致的保存失败和原文件重载 |
| [清场](../src/genesis/ecs/ecs.hpp#L566)后新实体的代次高于旧场景所有槽位。[引擎切场](../src/genesis/engine/engine.cpp#L859)清理脚本环境，包括已经移除组件的回调 | [槽位复用测试](../tests/test_cpu.cpp#L182)覆盖多次销毁和先小后大的场景切换。Lua 旧实体和组件引用失效，[旧回调](../tests/test_stage1_game_foundation.cpp#L298)无法再被新场景调用 |
| [BatchParamsUBO 测试](../tests/test_cpu.cpp#L947)按现有 112 字节布局核对偏移 0、64、80、96，并在保留 GLSL 的构建中核对四份生成着色器的字段顺序 | 保持现有 GPU 数据布局，修正了过期的 80 字节断言 |

**修复后实测**　原始复现程序返回 `cycle=0 stale=0`，不做任何层级修改直接清场时，旧句柄也已失效。

| 环境 | 结果 |
|---|---|
| macOS Release | CTest 14/14 通过，含 5 组移动端工具测试。Editor 906 项检查全部通过 |
| OpenGL、Vulkan、Metal、WebGPU | 926 项中 904 通过、22 跳过、0 失败，共 46,903 次检查。6 个场景的 36 组两两画面对比全部匹配。18 项限 WebGPU，另 4 项因设备或上下文能力跳过 |
| Chrome WebGPU | 7 个模板均从工程和独立包加载。另测横竖屏、中文字体、缺包 404，以及 Signal Rush 的点击、按键、计分、结束与刷新读档 |
| ECS 独立压力测试 | 临时 C++ 程序以固定种子 42 在同一个 World 上重复 500 轮，按独立父节点表核对 25 万次操作，拒绝 43,702 次成环请求。ASan 和 UBSan 均未报告异常 |

**验证边界**　数字 ID 只代表当前槽位，跨场景应保存带代次的句柄。预检失败会保留旧场景。嵌套 Prefab 或资源在实例化阶段才暴露的错误仍无完整回滚保证。本机未启用 V8，脚本行为实测覆盖 Lua。Android 实测使用独立 Player，未覆盖 iOS、多实例或嵌入宿主。

### Android 真机复测

2026-12-29 在 Redmi Note 9 Pro（Android 10 / API 29，Adreno 618，Vulkan）上，用独立包 `org.genesis.corecheck` 在大小不同的场景间切换，最后进入[透明特效实验室](../assets/scenes/overdraw_lab.scene.json)。引擎按 Release 配置编译，APK 使用调试签名并开启 `--profile`，按场景原画质运行。

- 50 次切场均检查旧实体、旧 Transform 和延迟写入。复用相同槽位的新对象未被旧引用改写。每轮先删除一个带脚本的实体，再通过 Lua 弱引用和垃圾回收确认回调已释放。第 1 轮另加载一次故意成环的场景，收到预期的 `cyclic parent`，原场景和脚本继续运行。进入实验室后脚本错误数为 0。
- 初测第 3 次恢复时，Android 窗口为 2400×1080，但 SurfaceFlinger 的活动缓冲区仍为 2168×978。[Android Vulkan 后端](../src/genesis/rhi/vulkan/vk_backend.cpp#L1348)现在在新 Surface 挂接后经过 1、4、16、64 帧时复查尺寸，仅在 Vulkan 返回不同的有效固定尺寸时重建交换链。[回归用例](../tests/test_p31_mobile.cpp#L14)覆盖延迟全屏化、零尺寸和未指定尺寸。
- 修复后使用相同的游戏包冷启动，8 轮前后台切换均保持同一进程，每轮恢复后实测图层、缓冲区和引擎输出均为 2400×1080。第 3 轮复现了临时尺寸，恢复 231 ms 后引擎发起了纠正。进程 PSS 从 377.4 MiB 到 379.9 MiB，8 轮不足以判断长时内存趋势。
- 在固定 2400×1080 的特效实验室中，持续渲染约 19–20 提交帧/秒，GPU 抽样约 51 ms。最后一次从轻量场景进入实验室时，最大提交间隔约 1.32 秒。此结果只代表该机的重特效样例，切场延迟和持续帧率仍有优化空间。

复测时冷启动验收包，等顶部出现 `PASS / 50 SCENE CHANGES / Vulkan`。返回桌面约 2 秒后重新进入，等待约 4 秒再比对 `Genesis profile` 的输出尺寸、SurfaceFlinger 对应图层的 `size` 和 `activeBuffer`。每次都检查暂停、恢复事件成对出现，进程号保持一致。可用下面的命令读取本次进程日志。

```sh
adb logcat -d --pid="$(adb shell pidof org.genesis.corecheck)" -s SDL/APP AndroidRuntime libc
```

### 桌面与编辑器验收

**人工复核**　打开一份可编辑场景，建立 A → B → C 三级父子关系。将 A 拖到 C 上，确认树保持原状。尝试打开下列内容的 `.scene.json`，确认出现 `cyclic parent` 且原场景仍可编辑。再把 C 移到 A 下，另存、重开，删除 A，确认 B 和 C 一起消失。

```json
{"entities":[{"name":"A","parent":"B"},{"name":"B","parent":"A"}]}
```

在已配置的 Release 构建目录中，从仓库根目录复测。AI 用例指向本机未监听的端口，走离线回退。浏览器要求本机已安装 Chrome、Playwright 和 Emscripten。

```sh
cmake --build build --parallel 8
(
export GENESIS_LLM_BASE_URL=http://127.0.0.1:1 GENESIS_LLM_API_KEY=offline GENESIS_LLM_MODEL=gpt-4.1
ctest --test-dir build --output-on-failure
build/bin/genesis_tests --all-backends
)
bash scripts/build_web_player.sh
python3.14 -B tools/test_web_player.py --editor build/bin/genesis_editor \
  2d_reflex 2d_memory 2d_ui_card 2d_platformer 2d_arcade 2d_top_down 3d_physics_arcade
```

## 修复前的评审发现

### 1. 高优先级 · 运行时允许把祖先挂到后代下

[World::setParent](../src/genesis/ecs/ecs.hpp#L356) 从孩子的**旧父节点**往上检查，没有沿候选父节点向上查找孩子。独立 C++ 复现中，先让 B 挂在 A 下、C 挂在 B 下，再执行 `setParent(A, C)`，三个 `parentOf` 查询确认了环。[编辑器拖拽](../editor/ui/scene_tree_dock.cpp#L418) 有独立保护，但[场景加载](../src/genesis/scene/scene_loader.cpp#L1788)和[脚本反射](../src/genesis/reflection/engine_bindings.cpp#L450)可以直接调用运行时接口。[递归销毁](../src/genesis/ecs/ecs.hpp#L281)依赖无环结构，遇到这种数据有递归不终止的风险。

建议在 World 统一拒绝环，验证失败时保持原树和层级版本不变。覆盖直接调用、脚本改父节点、场景导入和正常换父，再测试保存、重载和删除。

### 2. 高优先级 · 清场后旧句柄可能命中新对象

[World::clear](../src/genesis/ecs/ecs.hpp#L559) 清空实体记录，而 [isAlive](../src/genesis/ecs/ecs.hpp#L312) 只检查槽位、存活标志和 generation。独立复现中，清场前的第一个实体与清场后新建的第一个实体相等，旧句柄的 `isAlive` 返回真。[反射对象](../src/genesis/reflection/engine_bindings.cpp#L47)也依赖该检查。物理、视觉和联机部分路径已额外检查 `clearRevision()`，覆盖范围仍由各调用方决定。

建议保证会跨清场保存的实体引用携带世界代次，或让实体代次在清场后仍保持唯一。验收时在同一 World 连续换场，确认旧实体、组件引用和延迟回调均无法修改新对象。这里只复现了底层句柄重用，未观察到实际游戏存档受损。

下面是两项独立复现的核心操作。在 `a394d72` 上，两处标记的条件均为真。修复后两者都应为假。

```cpp
Genesis::ECS::World w;
auto a = w.createEntity("A"), b = w.createEntity("B"), c = w.createEntity("C");
w.setParent(b, a);
w.setParent(c, b);
w.setParent(a, c);
bool cyclic = w.parentOf(a) == c && w.parentOf(c) == b && w.parentOf(b) == a;
w.clear();
auto d = w.createEntity("D");
bool staleHandleValid = (a == d) && w.isAlive(a);
```

### 3. 中优先级 · 引擎单测有一处过期断言，CTest 默认跳过 GPU 组

[旧测试](../tests/test_cpu.cpp#L870)要求 `BatchParamsUBO` 占 80 字节。M3-5 新增两个四维向量后，[C++ 定义](../src/genesis/renderer/render_ubo.hpp#L196)与 [GLSL](../src/genesis/renderer/shaders/ui/batch.vert#L10) 均为 112 字节。当前证据指向测试预期过期。建议同步布局断言，并校验字段偏移和生成的着色器布局。

[CTest 入口](../CMakeLists.txt#L965)传入的 `--no-window` 在[测试程序](../tests/test_main.cpp#L391)中会关闭 GPU 测试。仓库另有[跨后端验证脚本](../scripts/verify_all.sh)。建议持续集成分别报告 CPU、Editor、图形后端、浏览器与 Studio 的结果，资源缺失或后端跳过也要列明。[AI 实时生成用例](../tests/test_v8_opt_ai_graph.cpp#L393)本次等候约 60 秒后走了离线回退，应将可复现的离线测试与真实服务质量评测分开。

### 4. 架构风险 · 多实例需要隔离反射和资源访问

[反射上下文](../src/genesis/reflection/engine_bindings.cpp#L38)使用进程内静态对象，[Engine 初始化](../src/genesis/engine/engine.cpp#L206)会写入当前引擎、世界和输入。[资源管线](../src/genesis/assets/asset_pipeline.cpp#L281)也通过全局活动管线安装读取钩子。即使实例各有 World，脚本和加载入口仍可能指向另一实例。这是源码审查发现的风险，未做多实例实测。

恢复 M4 后，建议用两个不同资源根目录放置同名文件，交错运行两实例、切换场景并按两种顺序销毁。分别核对脚本对象、纹理、输入和剩余实例的读写。

## 架构与能力边界

| 层次 | 已有设计和价值 | 后续成本或验证边界 |
|---|---|---|
| [Engine](../src/genesis/engine/engine.cpp#L585) 与 [ECS](../src/genesis/ecs/ecs.hpp#L609) | 稀疏集合存储组件，按稳定顺序执行系统。变换系统缓存层级顺序，按版本跳过未变对象 | ECS 主调度循环串行。先用大量活动角色、物理体和脚本测各系统 P95，再决定哪些读写可并发。资源异步任务与 GPU 异步计算另算 |
| [RHI](../src/genesis/rhi/capabilities.cpp#L249) 与 [FrameGraph](../src/genesis/framegraph/framegraph.cpp#L485) | 四后端共享接口，能报告设备支持、降级原因和实际执行路径。渲染图按资源依赖裁剪和复用资源 | [FrameExecutor](../src/genesis/renderer/render_system_frame.cpp#L3904) 所在文件 5,734 行，兼管编辑视口、透明队列、后处理和四种管线入口。适合先抽出透明绘制与视图准备，保留同场景截图回归 |
| 光照、材质与特效 | PBR、级联阴影、TAA、GPU 粒子、材质图、过绘热力图可用于真实编辑和诊断 | [Forward+](../src/genesis/renderer/forward_plus.hpp#L10) 在 CPU 分块，每块最多 31 盏局部光。[DDGI](P23_SOLSTICE.md#技术边界) 用固定 108 个 CPU 更新探针。[材质图](M14_MATERIAL_GRAPH.md#运行路径与适用范围)最多 32 节点、24 条指令。[虚拟纹理](P24_ATLAS.md)仅覆盖基础色 |
| 游戏系统 | 2D TileMap、UI、Prefab、3D 骨骼和状态机、Jolt、音频总线、行为树、相机交互已接入 | [导航](P43_NAV_BT.md)以 2.5D 高度场为主。[联机](P45_MULTIPLAYER.md)限桌面一主一客、1–32 个预置同步对象，尚不适合公网运营 |
| 编辑器、资源与 AI | [对象命令](../editor/core/editor_commands.cpp#L161)包含版本检查和撤销重做。[依赖闭包](P14_RESOURCE_BUDGET.md)配合打包、[AI 试玩与修订](GAME_STUDIO.md#多轮增量编辑)、[画面回归](P61_REGRESSION.md)形成可复查的制作流程 | 场景加载、编辑器组件表、反射和 [Python 场景说明](../tools/studio_component_schema.py)分别维护字段。建议对同一组件做创建、保存、加载、脚本访问、打包回放的往返测试 |
| 发布与运行时 | 桌面、[Web Player](P33_WEB.md) 与[移动独立应用](P31_MOBILE.md)可复用场景和游戏包 | 当前 Web 导出不含 V8、原生摄像头和 FFmpeg。本机桌面构建也未启用 V8。本轮未验证其他操作系统和真机 |

## 和开源项目相比

| 参照项目 | 可比较的部分 | 对 Genesis 的判断 |
|---|---|---|
| [Godot](https://docs.godotengine.org/en/stable/about/list_of_features.html) | 完整游戏制作、脚本扩展、2D/3D、导航与网络 | Genesis 已能完成小型作品的整条制作流程。跨团队复用、原生扩展、通用导航和网络工具仍优先参考 Godot |
| [Cocos Engine](https://github.com/cocos/cocos-engine) | 开源运行时与 Creator 配合使用，覆盖 TypeScript、原生、Web 和多个小游戏平台 | 以小游戏渠道上线为目标时，Cocos 的平台接入更完整。Genesis 的优势集中在自定义渲染、效果诊断与 AI 修改后回放 |
| [Bevy](https://bevy.org/learn/quick-start/getting-started/ecs/) | ECS 调度 | Bevy 支持在依赖允许时并行执行系统。Genesis 的顺序模型容易跟踪，尚未证明高负载下的多核扩展能力 |
| [Three.js](https://github.com/mrdoob/three.js) | Web 3D 画面与站点体积 | 四个静态场景视觉接近。轻量展示的下载成本明显偏向 Three.js，Genesis 同时携带游戏运行时 |
| [Filament](https://github.com/google/filament) | PBR、移动渲染和宿主集成 | 材质与光照有可比范围。Filament 提供稳定发行包、Android Maven 依赖和配套材质工具。Genesis 独立 Player 已可用，嵌入式交付仍待 M4 |

前三项按官方能力和本仓库实现做定性比较。只有 Three.js 与 Filament 运行了同输入测试，版本固定为仓库基准版本。

## 修复前的基线测试与复测方法

Apple M4 Max，macOS，Chrome 159。每个场景 960 × 540，预热 30 帧，采样 90 帧。下表采用四后端测试结束后单独运行的结果。前三个体积列包含运行时和资源，逐文件 gzip 后求和，单位 MiB。SSIM 越高表示亮度结构越接近。

| 场景 | Genesis | Three.js 0.188.0 | Filament 1.53.4 | Genesis 对 Three.js SSIM | Genesis 对 Filament SSIM |
|---|---:|---:|---:|---:|---:|
| 头盔 | 7.56 | 3.69 | 5.23 | 0.98440 | 0.95288 |
| 材质展廊 | 4.45 | 0.65 | 2.19 | 0.98390 | 0.92888 |
| 汽车 | 6.96 | 3.08 | 4.62 | 0.95281 | 0.92510 |
| 角色 | 18.34 | 14.47 | 16.01 | 0.97138 | 0.95132 |

展廊里三套渲染器都能透过玻璃看到竖线。Genesis 的竖线比 Three.js 清晰，Filament 的背景和绒面更暗。SSIM 只能定位外观差异，不能判定物理准确性。Genesis 使用 WebGPU，两套参照使用 WebGL 2，浏览器回调间隔中位数均约 16.7 ms，无法据此比较 GPU 性能。参见[相机、光照及计量条件](M11_REFERENCE.md#对照条件)。

原生 Player 的 4 场景 × 4 后端均完成基线录制，相对同轮 OpenGL 的最低 SSIM 为 0.99405。Metal 角色场景的进程峰值 RSS 约 621 MiB，GPU 纹理缓存约 256 MiB，两者可能重叠。静态场景无法代表大量角色、动态光源和长时间运行。

真机数据仅引用此前的 [M2-4 Camera Lab 压力测试](M24_EFFECT_QUALITY.md)。Auto + Adaptive 下，iPhone 14 和 Redmi Note 9 Pro 分别为 56.47 和 9.67 提交帧/秒。两机画质与内部尺寸不同，Redmi 降到 1200 × 540 仍未达到 30。该结果说明这套重效果配置需要进一步控制成本，不能外推到所有游戏。

| 本机验证 | 结果 |
|---|---|
| 非移动端 CTest | 9 组中 8 组通过。Editor 完成 901 项检查。失败组为下述同一条布局断言 |
| 引擎四后端套件 | 918 项中 895 通过、22 跳过、1 失败。共 46,725 次检查。6 个内置场景的 36 组后端两两比对全部通过 |
| Python Studio | 247 项中 232 通过、15 跳过。未据此评估真实模型的创作与修订质量 |

在已有 Release 与 Web 构建、浏览器及本地依赖缓存的环境中，可从仓库根目录按以下命令分别复测。最后一条会生成可离线浏览的分屏对照、差异热力图和 JSON 数据。

```sh
ctest --test-dir build -E 'genesis_mobile_' --output-on-failure
build/bin/genesis_tests --all-backends
python3.14 -B -m unittest discover -s tools -p 'test_studio*.py'
python3.14 -B tools/genesis_reference.py --out build/reference/engine-review-a394d72 --native all
```

**后续建议**　核心修复验收后，用一个完整小游戏反复执行编辑、打包、切场、重载和长时间试玩，跟踪帧耗时 P95、内存增长与旧引用失效，判断能否扩大使用范围。
