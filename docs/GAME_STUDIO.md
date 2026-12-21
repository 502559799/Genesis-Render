# AI Game Studio 与 Game Center

顶部的 **AI Game Studio** 负责创建与修改游戏，**Game Center** 负责找回旧作。窄窗口可从 `Scene` 菜单进入。`Game` 是试玩画面，底部的 `AI Copilot` 仍用于生成场景和模型。

- 想修改规则、角色行为、界面或场景，选择 [Game Agent](#game-agent)。模型以 Lua 模板为起点，可以直接修改代码和场景。
- 想在没有模型、网络或 Python 的环境中快速试玩，选择 [Local templates](#local-templates)。这个模式只改五个参数。
- 想找回工程、预览包或生成旧游戏的截图，打开 [Game Center](#game-center)。

## 在 Mac 上构建

在仓库根目录执行。`GENESIS_BUILD_TOOLS=ON` 会构建配套的 `genesis_player`。保留源码目录中的 `tools/`、`skills/` 和 `assets/`。

```bash
cmake -S . -B build -DGENESIS_BUILD_EDITOR=ON -DGENESIS_BUILD_DEMO=ON -DGENESIS_BUILD_TOOLS=ON -DGENESIS_BUILD_TESTS=ON
cmake --build build -j 8
./build/bin/genesis_editor --backend metal --workspace center
```

## Game Agent

macOS / Linux 下需要 Python 3.10+、NumPy 和 Pillow。使用已配好的 Python 或在仓库根目录执行：

```bash
python3 -m venv .venv
.venv/bin/python -m pip install numpy pillow
export GENESIS_STUDIO_PYTHON="$PWD/.venv/bin/python"
./build/bin/genesis_editor --backend metal --workspace agent
```

`GENESIS_STUDIO_PYTHON` 为可选的解释器绝对路径，默认使用构建时找到的 Python。生成玩法复用编辑器的 `LlmClient` 配置。也可在启动前设置 `GENESIS_LLM_BASE_URL`、`GENESIS_LLM_MODEL`、`GENESIS_LLM_API_KEY`，不要将密钥写进工程。打开页签不会发起生成请求。

1. 新建时填 `Project name` 和父目录，目标文件夹必须不存在。已有工程可从 Game Center 点 `Continue editing`，选择 `Game Agent`。先用 `Cmd+S` 保存当前场景。
2. 输入“做一款星空躲避游戏，按 E 开启持续 1 秒的护盾，冷却 3 秒，右上角显示冷却进度”，点 **`Review design`**。已有游戏可以直接描述要改什么。核对[设计和验收条件](#结构化设计审阅)，点 **`Generate & Test`** 继续。等待模型时可查看阶段、模型名称和文本生成进度；`Cancel draft` 会停止本地请求并放弃临时工程，不能保证服务端停止计费。
3. 如果有外部素材，先[确认任务与成本](#外部素材与费用确认)。工作区显示设计、写入、验证、修复、打包和回放进度。成功后看试玩截图、`Files & test results` 和文本差异。**`Apply & Play`** 才会写入目标目录并切到 `Game`；`Discard draft` 不改源文件。审阅期间如果外部修改了原工程，应用会被拒绝。
4. 再打开 `AI Game Studio → Game Agent`，可在 `Conversation` 看已应用的对话。输入“护盾结束时播放提示音”继续修改。参见[多轮增量编辑](#多轮增量编辑)保留旧玩法验收、撤销或重做。

**测试范围**：[`tools/studio_agent.py`](../tools/studio_agent.py) 读取仓库 [Genesis Game Studio 工作流](../skills/genesis-game-studio/SKILL.md)，通过 `GenesisMcpServer` 调用现有 CLI、引擎 API 反射、Asset Hub 和 Player。初次实现后最多再修复两轮。使用当前后端，固定步长与随机种子，在临时副本中发送输入，检查 Lua 错误、`__GENESIS_PLAYTEST__.snapshot()` 状态变化及非空截图。再在独立目录回放 `.gpkg`，校验输入前后快照与工程一致。可勾选 `Also run four-backend Bench`，此时还要求四后端画面一致性检查通过、评分至少 85 分。自动检查不能证明玩法完全符合描述，应用后还需亲自试玩。

**数据与限制**：只对信任的工程和模型使用。从 `Review design` 开始，设计与实现阶段会把描述、最近最多 6 轮记录、设计、相关 Lua、场景和预制体文本、资源名与帧规格、引擎 API 以及必要的诊断发给配置的模型。Player 在确认写入前就会本地运行草稿。支持以工程根目录为 `asset_root`，包含 `genesis.project.json`、`scenes/main.scene.json`、`scripts/main.lua` 的标准 Lua 工程。模型能改入口脚本、`scripts/lib` 模块、场景和设计中批准的 UI 预制体，不能直接执行终端命令。默认本地制作图片和音频，不调用外部生图或 3D 服务。

### 原生组件化生成

Game Agent 新建游戏时，2D 和 3D 采用同一套分工。Local templates 和 CLI 种子工程保留已有实现。

2D 工作区的 HUD 设计框读取工程清单中的 `window.width` 和 `window.height`，无有效清单时使用 1280×720。设计框展示保存的布局，运行时由脚本切换的面板、颜色与文字请在 `Game` 中确认。

| 内容 | 放在哪里 | 如何修改 |
|---|---|---|
| 标题、菜单、HUD、按钮、结果页 | 场景中有名称的 `UILayout` 与 `UIWidget` 节点 | 在 2D 工作区调整锚点、位置、字号和颜色，重复控件用 [Prefab](UI_AND_PREFAB.md) |
| 棋盘、角色、相机、灯光、音源、视频和序列帧 | 对应的场景组件 | 在 Inspector 调整资源、变换和组件属性 |
| 规则、AI、输入和状态 | Lua 模块 | 在 `tick` 读取 `genesis.ui_clicked("undo")` 等事件，状态变化后更新文本、值和显隐 |
| 选中环、轨迹、落点和瞬时特效 | 复用 CommandBuffer 或粒子组件 | 避免每帧重建节点。摇杆等特殊输入仍可用 GameUI |

**编辑已有工程**时先保存场景。默认保留已有布局、父子关系、样式、绘制顺序和预制体覆盖，旧脚本界面可继续使用。需要重新排版或迁移旧界面时，勾选 `Edit or migrate UI` 再点 `Review design`。授权只随本次草稿及其续作生效。修改按钮 ID 会影响 Lua 和历史回放，应优先保留 ID。取消 `Keep previous checks` 仅重置历史回放，不授予布局修改权。

**审阅与复验**

1. 设计页的 `Scene UI` 列出控件 ID、类型、一个应能看到的控件和预制体路径。MCP 的 `genesis_get_scene_schema` 提供场景序列化字段、事件和示例，`genesis_get_api_schema` 提供当前 Player 的脚本接口。Agent 使用同源精简版场景说明。
2. 自动检查会遍历入口场景引用的 Lua 和预制体，检查资源引用、循环依赖与旧式绘制调用。Player 在脚本启动前记录已加载的控件，包括隐藏的结果页。工程和独立包分别回放，检查控件 ID、类型、布局、实体归属及可见探针。可见的 ID 一致仍需人工确认遮挡、配色和不同屏幕下的可用性。静态检查覆盖常见的直接调用和局部别名，不能证明任意 Lua 都不会修改布局。
3. 人工验收可在工程副本里移动一个面板，修改一个按钮的颜色并保存。让 Agent 只改得分或 AI，核对草稿差异没有还原布局。再执行 `Verify & Cover`，检查试玩和包回放。对复用的按钮，分别检查实例覆盖与模板修改的影响范围。

本地无需模型账户即可回归。构建 `GenesisAgentTests` 和 `GenesisPlayer` 后执行 `./build/bin/genesis_agent_tests`，再运行 `python3 -m unittest discover -s tools -p 'test_studio*.py'`。在 Mac 上设置 `GENESIS_STUDIO_GPU=metal GENESIS_STUDIO_TEST_BACKEND=metal` 可启用真实 Player 和本地模型协议测试。

### 结构化设计审阅

1. **对照原文。** `Review design` 用现有设计请求同时生成玩法目标、核心循环、操作、结算、视角与画风、额外假设及素材清单。原文按换行和标点拆成 `#1` 等片段，超过 16 段时尾部合并。每段至少关联一项 `R1` 等验收条件，最多 24 项。缺段、无效字段或同一字段互相矛盾的比较会要求模型修正一次，仍无效则停止。编号齐全不等于语义正确，请核对数字、禁止项和模型假设。
2. **先审后做。** 此时仅有临时工程和计划，尚未生成计划中的素材、报价、写入玩法或发布。`REWRITE` 表示将替换入口玩法。`Revise prompt` 丢弃计划并保留输入，修改后需重新选择外部选项。`Generate & Test` 复用已确认的设计；它不等于批准素材费用，也不等于应用工程。外部素材仍要单独确认报价。
3. **区分自动与人工验收。** `increase / decrease` 检查数值增减，`changed` 检查同类型标量是否改变，`becomes` 检查从不同值变为指定值。只比较一组输入前后的 `__GENESIS_PLAYTEST__.snapshot()` 顶层字段。工程和独立包均需通过，失败时携带条件编号修复，不会仅因计时器变化而放过未触发的护盾。`manual` 不计入自动通过项。所有条件均为 `manual` 时仍只做原有技术检查。
4. **复验。** 查看 `Design & acceptance criteria` 和 `Files & test results`。`Apply & Play` 后 `GAME_DESIGN.md` 保留设计和条件，`.studio/chat.json` 保存本轮结构化设计。`Verify & Cover` 离线复用最近一次应用的输入与条件，以及本轮明确保留的回归测试。旧工程没有条件时保持原流程。

**Mac 验收示例**：重编并重启，进入 `AI Game Studio → Game Agent`，用上面的护盾需求核对四个原文片段。可要求模型在开始游戏后按 E，立即检查 `shield_active becomes true`。右上角位置、持续 1 秒和冷却 3 秒需实际试玩，不应因一次状态检查通过就视为全部完成。先试一次 `Revise prompt` 确认没有落盘，再生成、应用和离线复验。

**无需付费的回归**：`cmake --build build --target GenesisEditor GenesisAgentTests GenesisPlayer -j 6` 后执行 `SDL_AUDIODRIVER=dummy ./build/bin/genesis_agent_tests`。使用本地模型回复样本、真实 Player 和独立包，检查向右移动得分变为 42、手工检查项、撤销和重新验证。`PYTHONPATH=tools python3 -B -m unittest test_studio_brief test_studio_resume` 覆盖缺段、冲突条件、费用分离及中断续作。

### 多轮增量编辑

从 `Game Center → Continue editing → Game Agent` 打开已有工程，默认勾选 `Keep previous checks`。在 `Review design` 对照 `-1`（上轮）、`-2`、`-3` 的提示、快照比较和素材路径。以前只保存一轮检查的工程从最近一轮开始积累。若原来要求向右加 42 分，现在有意改为 84 分，请取消勾选，确认设计中的 `RESET`。整体重做 `REWRITE` 同样会重置旧检查。重置不删除对话，下一次增量修改从新规则开始。

每个候选版本只打一次包。当前输入与保留的最多三组旧输入分别从干净的工程和独立包开始，互不继承存档。每组按原条件检查玩法、素材引用和两帧画面，不要求不同操作产生同一画面。旧规则失败会带上 `Previous turn -N` 进入原有修复流程；模型不能改写旧验收输入。视觉修订也须通过相同回归。结果页的 `Design & acceptance criteria` 和 `Asset assembly` 按轮次展示要求和证据；`manual` 仍须人工确认。未记录的操作和超出三轮的条件不会自动覆盖。

`Studio history` 显示当前可撤销、可重做的步数。`Restore previous` 和 `Redo update` 每次回退或重做一步，合计保留最近 8 步已应用更新；包括实际发生变化的 Lua、场景、设计、素材、对话、封面及游戏包。新建工程本身不会被撤销。只生成、复验或放弃草稿不改变历史；在回退后应用新草稿（包括更新封面和包）会清空重做分支。恢复时校验索引及要替换的文件，遇到外部修改会停止。旧单步备份在首次写入时迁移。备份在工程 `.studio` 内，占用本地空间，不进入游戏包，不代替独立备份。

**Mac 验收**：

1. 构建并启动新版 Editor，建议用已验收工程的副本（复制时保留 `.studio`）。例如，打开生日游戏后要求“只将标题改为星光许愿派对，保留吹蜡烛和所有素材”，保留旧检查。核对设计，生成并应用。文本模型可能计费，无需勾选外部素材。
2. 再要求“只将重新许愿按钮改为再许一个愿”。结果中应有 `Previous turn -1` 和 `Previous turn -2`，原游戏的六次撅嘴回放、胜利条件和素材仍需通过。应用后点 `Verify & Cover` 离线复验，查看结果后放弃草稿，避免产生额外历史步骤。摄像头效果仍需手动授权验证。
3. 连续两次 `Restore previous` 检查按钮和标题先后恢复，重启后再两次 `Redo update`，确认对话与游戏一起恢复。最后可回退一步并应用其他改动，确认旧重做分支已清空。

无模型费用的测试：`PYTHONPATH=tools python3 -B -m unittest test_studio_history`。另运行上文的 `genesis_agent_tests`，真实 Player 会在新加的左移 7 分通过、原右移 42 分被意外改为 43 分时拦截草稿，用固定回复修复后复验工程及包。

### 屏幕精灵与离线画面检查

场景 `components.sprite` 和脚本 `SpriteAnimation` 使用同一套尺寸规则。`size` 是**一个数值宽度**，高度按单帧比例计算。`screen_position` 以逻辑视口左上角为原点，表示图片左上角，不是中心。比如把宽 48、高 64 的角色居中放在 `(cx,cy)`，写 `sp.size=48`、`sp.screen_position=vec3(cx-24,cy-32,0)`；背景从 `[0,0,0]` 开始。非等比窗口需要对场景、特效和 HUD 使用相同的缩放和留边。脚底锚点需考虑透明边距，镜像前先核对原图朝向。

- 静态图使用 `columns=1, rows=1, frame_count=1`。`playing=false` 冻结当前帧，隐藏用 `visible=false`。场景 `size:[w,h]` 会在 CLI 校验和场景加载时报告实体与字段，Lua 中 `sp.size=vec2(w,h)` 会报告脚本行和实际类型，旧值不会被写成 0。
- 合成顺序为场景及后处理、按 `z_index` 排序的屏幕精灵与视频、`after_post` 特效、屏幕文字、`Overlay`（含 GameUI）。全屏背景的层级应低于角色。屏幕 PNG 默认保留显示色，世界空间材质继续参与线性光照。
- `Generate & Test` 和 `Verify & Cover` 都会做本地画面检查，无需开启 `Visual review`。在相同后端、随机种子和 1/60 秒步长下，工程与独立包各执行一次相同输入。输入结束后截取封面，约 100 ms 后再截一帧。第二帧不保存为封面，仅在生成时另行勾选 [Compare frames & assets](#双帧装配复核与修复) 才会参与模型复核。
- 新建、整体重做或经设计审阅增量修改 2D 游戏时，素材计划的 `sprite.role` 为 `actor`（默认角色）、`target`（交互目标）、`effect`（短时特效）或 `variant`（替代造型、后续关卡）。在两帧实际游戏中，每张新生成的角色和目标图都须独立匹配；有背景时至少匹配其中一张。本地和外部绘图使用相同规则。请把测试动作结束点选在角色可见、无遮挡的游玩状态。特效和替代图无需同时出现。该轮的 `screen_art` 随输入保存在本地历史，`Verify & Cover` 复用最近一轮的规则。无此记录的旧工程仍做可采样图片检查，不猜测哪张是主角。
- Player 提供 `screen_sprites` 的提交状态以及 GameUI 图片实际使用的 UV 和颜色。Studio 将截图与 PNG 对应帧的不透明部分比对，考虑逻辑视口、旋转、翻转、裁剪与调色。只提交绘制命令、只露出一列像素，或球出现但必需角色被遮住，均不能作为通过依据。可见区域至少为 4×4 像素，且要有至少 16 个像素匹配。对必需图片，过度透明、同名歧义或无法采样也会要求修正。每帧最多记录 256 个 ECS 精灵，优先抽样计划内的图片，最多 16 种 PNG，每种最多尝试两个实例。`PNG pixel matches` 为封面匹配图片数/可采样图片数，不是像素百分比。
- 两组回放逐帧比对 Lua 快照和匹配的图片身份。任一对截图的 RGB 任一通道平均绝对误差超过 12（满值 255），或超过 10% 的像素有通道相差大于 32，会以 `Package replay` 报错并停止发布。较小漂移（最差通道均差超过 2）仅提示。若有差异，检查资源是否打包、随机数与特效是否依赖系统时间。双帧抽样不能证明所有动作、关卡或玩法还原度。

**Mac 复验**：在仓库根目录运行 `cmake --build build --target GenesisEditor GenesisPlayer GenesisTests -j 6`，再运行 `./build/bin/genesis_tests --filter video_sprite --all-backends`。保存工作并处理未完成草稿后，重启新版 Editor，在 `Game Center → Continue editing → Game Agent → Verify & Cover` 查看试玩截图、`2 frame pairs checked` 和最大通道均差。检查开局后背景、角色、特效和文字同时可见，再点 `Apply & Play`。切换窗口比例、移动、暂停和恢复，最后用 `./build/bin/genesis_player --package "/完整路径/packages/studio-verified.gpkg" --backend metal` 对照。验证旧游戏不会自动重写错误脚本。

### 游戏文字与图集

Web Player 使用浏览器的 Canvas 2D 为主字体缺失的常用中日韩字形生成覆盖图，随后复用 SDF 图集。只有遇到新字形时才需要栅格化，实际字形取决于浏览器可用字体。旧 Web 导出需重新构建 Web Player 并再次导出才能使用该功能。

- 重新构建 Editor 和 Player 后重启。`Game Center → Preview` 可直接看已有工程；以前保存的封面不会自动重绘。要离线检查并刷新封面，点 `Continue editing → Game Agent → Verify & Cover`，看完截图和提示后再 `Apply & Play`。不会重新设计关卡或重绘已有素材。
- 游戏 HUD 和 3D 文字共用 SDF 字体缓存。英文字形预热，其余按需烘焙；图集分页追加，R8 纹理合计上限 16 MiB。中文依赖目标机器上的字体，不会把系统字体打进包。可在启动 Editor、Player 或 Demo 前设置 `GENESIS_FONT_FALLBACK` 指向可信的本机 `.ttf` 或 `.ttc` 文件（首个字库）；随后才尝试系统候选字体。缺字时查日志的 `U+…`，换有对应字形的字体后重启。没有覆盖所有文字系统、复杂排版或彩色表情。
- `game_ui:button(id,text,x,y,w,h,bg,hover_bg,text_color,font_size)`：省略文字色或传 `nil` 时按背景明暗调整，兼容旧脚本在文字色位置传数字 `0`。显式 `color(0,0,0)` 仍是黑色。文字过长时缩小字号。
- 水平等宽图集用 `game_ui:spriteFrame(path,x,y,w,h,frames,frame,tint)`；`frame` 从 0 开始，`tint` 可省略。例如 8 帧、每秒 10 帧用 `math.floor(elapsed * 10) % 8`，在游戏暂停时停止更新 `elapsed`。无效帧返回 `false`，不绘制。场景角色优先用 Sprite / Sequence Animation 组件。
- 仅当旧版 `game_ui:image` 没传 UV、绘制区域近方形，且图片符合 4–8 个独立 64×64 透明角色单元等条件时，自动显示第 0 帧并提示 `sheet_fallback`。这不能推断跑步、待机或暂停时序。要强制绘制整图，显式传 `vec2(0,0), vec2(1,1)` 作为 UV。

### 外部素材与费用确认

在 `AI Game Studio → Game Agent` 操作，无需切到底部 Copilot。打开面板不会查询账户或提交素材。以下外部选项默认关闭，只随当前草稿生效。`Verify & Cover` 始终离线。

1. **查看配置**：点 `Check providers`。语言模型取自 Editor 的本地配置，不发测试提示词。图片与模型复用 `~/.config/genesis-render/providers.local.json` 中的 `image.cmd`、`3d.cmd`（可信 CLI 的命令数组），可分别设 `capability`、`max_credits`。CLI 自行管理登录。查询会调用 `quota` 和 `capabilities`，可能联网；不提交生成，不发送工程或游戏描述。相同命令只查一次、合并计算额度。`Provider status` 为查询时的快照，不代表服务已接受任务。
2. **选择素材**：`External artwork` 用 `gen-image` 生成角色、图集、特效、背景或概念图；音频仍在本地合成。`External 3D` 用 `gen-3d` 请求带材质的 GLB；不选外部图片时使用文字描述。`Auto-rig (humanoids)` 允许为适合的人形角色请求 `--rig`，道具无需绑定。已有工程会把可复用的模型路径提供给设计阶段，不强制重新生成。
3. **检查清单**：点 `Review design`，语言模型先设计玩法和素材，**文本费用从此时就可能产生**。核对后点 `Generate & Test`。如果计划包含外部素材，`REVIEW ASSET COSTS` 会列出相对路径、素材描述、概念图上传关系、模型、绑定、预计费用及扣费上限。没有外部任务就直接进行实现和试玩。发现计划不符可 `Discard draft` 后修改描述。
4. **授权一次**：`Approve & continue` 会重新查价。若模型、相关报价、配置或素材计划改变，需重新确认；已知余额不足或超出单项预算会停止。仅经批准的待办项会实际提交。批准不等于写入工程，仍需通过试玩并手动 `Apply & Play`。
5. **中断和重试**：已验证的素材保留在临时草稿中。素材失败时按下方步骤查原任务或重新报价；后续玩法实现中断时，`Resume draft` 只重试文字步骤。关闭编辑器、放弃草稿或切换工程会清理临时副本。

**AI Studio CLI 示例**：本机适配器使用 CLI 配置的服务端点。典型能力为 `gpt-image-2.image_gen`、`tripo3d.model_gen` 和 `tripo3d.rigging`；具体可用性和价格以查询及服务结算为准。整张图集算一个图片任务，单次图片上限 30 credits，建模和绑定各自上限 100 credits，本机配置可进一步降低上限。`--rig` 会让同一个 `--max-credits` 分别作用于建模和绑定。例如某次概念图、建模、绑定分别报价 5、30、10，合计报价为 45，上限为 5 + 2 × 30 = 65。这是计算示例，不是实时价格。旧 CLI 明确不支持查询时按限额估算并提示未知项；查询鉴权失败或结果异常会中止提交。上限依赖配置的 CLI 执行，不含语言模型或视觉复核。

**Mac 端人工验收**：用新目录测试，先核对清单，若不想产生外部素材费用，在批准前放弃。

- 2D：只选 `External artwork`，输入“制作一款原创 2D 收集游戏，生成一张森林背景、一张四帧小机器人跑步图集，A/D 移动。”核对报价中按两张图片计费。实际批准并应用后，检查背景、角色边缘和分帧播放。实现阶段会检查外部精灵和背景是否在入口场景或其引用的 Lua 中有对应路径；未引用会要求修复代码。
- 3D：勾选 `External artwork`、`External 3D` 和 `Auto-rig`，输入“做一个原创 3D 跳跃游戏。先画黄衣信使的全身正面 A 姿概念图，用它生成带骨骼的角色。角色静止待机，A/D 移动切换走路，空格跳跃。”检查报价中包含概念图、模型和绑定。实际批准后，检查 `Files & test results` 中的 `textures/*.png`、`models/*.glb` 和入口场景，应用后检查角色材质与移动时的动作。

只允许将当前草稿新生成并校验过的概念图作为 3D 输入，不会上传已有工程图片。模型生成后会检查可绘制网格、内嵌资源、所需蒙皮和实际动画，并要求入口场景中有使用它的具名、可见、非零缩放实体。这些检查不能保证角色一定在镜头内、风格匹配或手感理想。

### 素材装配验收

`Review design` 先列出本轮新素材。确认后复用 Asset Hub 的本地生成器、外部 CLI、报价和任务恢复流程。成功后，试玩截图下的 **`Asset assembly`** 按文件显示 `local` / `external`、用途与检查结果。`Files & test results` 的 `assembly` 提供逐项数据。没申请新素材时不会显示空清单。

- **文件和引用**：将实际生成的文件与独立 `.gpkg` 内同名条目逐项核对大小、CRC 和解压后内容摘要。缺失、重复路径或内容不符均不能应用。不同路径内容相同会提示核对。场景组件或可达 Lua 必须使用本轮图片与音频的字面路径；不把设计文档、注释或未引用模块当作装配。概念图只供模型生成，不能拿来当游戏精灵。
- **2D**：`PNG pixel match (2/2)` 表示工程和独立包的两次截图都匹配。已提交的多帧图集必须取一个对齐的单元格，允许翻转和 ECS 半像素内缩。整条图集、错误网格、隐式回退首帧均不通过。短时特效等若未出现在采样帧，只标 `reference only`，请触发后自行检查。
- **3D**：`main-view bounds (2/2)` 表示两次截图都在主相机绘制列表中找到了对应 GLB，且至少一个网格的包围盒投影与视口重叠不小于 4×4 像素。指定 `anchor` 时须为该枢轴的直接子实体，其他装饰副本不算。检查使用运行时变换与动画包围盒，仅在请求模型诊断的试玩截图时执行。它不证明最终像素未被遮挡，也不能判断造型、镜头方向或交互手感是否正确。
- **音频**：`WAV and reference` 只表示 PCM 文件可读且存在字面引用。请实际检查音量、触发次数、循环和离开游戏后是否停止。引用检查不能证明相应代码分支已执行。
- **复验与恢复**：`Apply & Play` 后 `.studio/chat.json` 保存本轮装配要求，不保存素材报价和提交凭据。`Verify & Cover` 逐轮按保留的记录重新读取本地素材、测量 GLB、打包和回放，不会重新提交素材。旧工程没有记录时沿用旧检查。装配错误进入原有玩法修复流程，复用已生成素材；若包内文件不一致或 Player 缺少 GLB 诊断，则暂停草稿，排查后 `Resume draft` 用原文件重新校验。

**Mac 验收**：执行 `cmake --build build --target GenesisEditor GenesisPlayer GenesisAgentTests -j 6`，重启 `./build/bin/genesis_editor --backend metal --workspace agent`。

1. 保持外部素材关闭。输入“做一款 2D 星空收集游戏，本地生成星空背景、四帧飞船和一枚星星。A/D 移动，拾取加分并播放一次金币音效。试玩结束时飞船和下一枚星星都在画面里。”检查 `Review design` 清单包含这些素材，再 `Generate & Test`。文本模型仍可能计费。
2. 对照 `Asset assembly` 和截图，检查飞船不是一整条图集。`Apply & Play` 后试玩，再 `Verify & Cover` 对照结果。可用 `./build/bin/genesis_player --package "/完整路径/packages/studio-verified.gpkg" --backend metal` 单独试玩。
3. 无需外部费用的 3D 回归：`PYTHONPATH=tools GENESIS_STUDIO_GPU=metal SDL_AUDIODRIVER=dummy python3 -B -m unittest test_studio_asset_jobs.AssetWorkflowTest.test_concept_through_asset_hub_to_real_player_and_standalone_package`。本地模拟服务回复，用仓库骨骼模型和真实 Player，先让 Lua 把交互角色移出镜头、保留可见副本，确认失败后只修复游戏，再回放并离线复验。将 `metal` 换成 `gl`、`vulkan` 或 `webgpu` 可验证其他后端。

### 3D 资产装配与镜头检查

- **生成前**：同一批次有两个及以上 GLB 时，每个模型必须列出 `parts`（1–8 个小写标识）。每个部件只有一个归属。漏填、重复部件、重复交互枢轴、相同建模描述或重复概念图请求会在报价前退回修正。在费用清单核对 `Owns`、交互枢轴和朝向。例如投篮机可拆为空机柜、带篮圈和篮网的篮板、可动球。重复道具在不同位置实例化同一个 GLB。旧断点按原待办清单继续，不因缺少新字段而重新生成已完成的模型。
- **装配时**：Studio 在本地测量活动场景中的三角形，计入 GLB 节点变换。实现阶段会收到 `geometry.min/max` 和 `front_hint`，不会收到模型文件本身。只有后部明显高、前部低且开阔的静态道具才有朝向提示，骨骼、动画和不确定模型返回 `unknown`。`auto_normalize_size` 按最长边缩放；`ground_align` 以旋转缩放后的包围盒底面中心对齐。对居中运动的球体，应设 `ground_align:false`。
- **生成校验**：检查同一模型的重复摆放、静态模型是否完全在 640×360 初始镜头外。`face_camera:true` 在有可靠线索时检查低端朝向，考虑镜像、倾斜和正交相机。`anchor` 必须是独立、仅平移、不挂网格的根节点；交互网格须直接挂在该节点下，且枢轴须在旋转缩放后的有向包围盒内。可见装饰副本不能代替交互实例。失败时进入玩法修复流程，复用已完成素材。只对单活动相机和可解析变换执行视锥判断，复杂父级变换、动画与运行中移动的镜头需人工检查。
- **旧工程**：`Verify & Cover` 离线分析入口场景中前 3 个符合 Studio 路径规则的不同 GLB。`Check initial 3D layout` 是排查建议，不会写回旋转，也不会触发新建模。若相机从 +Z 看向原点，模型开口朝 +X，可试 `transform.euler: [0,-90,0]`。不要把这个角度套在所有模型上。

**验收投篮类游戏**：在 `Game` 检查待发球、完整轨迹、目标和 HUD；切换到 `Scene` 从侧面看回球坡和篮板是否相交，确认没有第二只固定球或重复篮筐。用同一个目标节点定位网格、反弹、判分与特效。分别测试进球和投偏，检查 `shots`、`hits`、`score`（脚本快照提供时）及独立包回放。包围盒测试不能识别所有网格内嵌装饰、遮挡或精确接触点，技术试玩通过不代表这些项目已经合格。

### 素材超时与原任务查询

**先保留窗口，不要点 `Discard draft`。** 超时只说明本次等待结束，不能据此判断服务端任务是否完成或扣费。按面板上实际出现的按钮操作：

- `Check original task`：优先重处理草稿中已保留的原始 PNG，否则只查询已记录的任务，完成后下载同一资源，按首次生成的 PNG、图集或 GLB 规则校验。仍在运行、无法确认或下载中断时，保留任务 ID，稍后再查。不会自动重发。若已恢复最后一项，清单会显示新增素材费用为 0，仍需确认才继续请求玩法代码。
- `Use local background`：仅限失败的独立背景。先检查 `LOCAL background: textures/…png (0 credits)` 和剩余付费项，再决定是否 `Approve & continue`。确认后按原文件名绘制 640×360 本地背景；木板舞台支持木纹、暗角与青绿色角饰。不会为该图发起新的生图请求，也不会取消或退款旧任务。此选项不适用于角色精灵、3D 参考图或模型。
- `Review retry cost`：无任务 ID、原任务已失败或产物校验失败时，重新核对未完成项费用。若清单出现 `New submission`，意味着批准后将重新提交该项，**请先在服务端核对上次记录和扣费**。绑定任务有单独的 ID 时优先恢复该任务；若只拿到静态模型、无法恢复所需绑定，重新批准的单位仍是整个 `gen-3d --rig`。

**AI Studio 图片进度已到 100% 但没有文件**：`resolving output` 表示正在获取原任务的下载链接，`downloading` 才表示开始下载。两步中断均可用 `Check original task` 重查。恢复成功后，`Already verified, no new charge` 会列出已复用的素材；只有剩余项进入新报价。这不代表原任务未计费。

首次生成和恢复复用同一套取图逻辑。对带类型的图片任务，核对任务 ID、资源号和 `Outputs` 中的 PNG 标识 `image:<资源号>:<序号>`，再通过 `assets/download` 获取临时链接；不把图片计费资源号当作模型 ID 调用 `assets/detail`。链接不写入断点。旧草稿只需保留原任务回执，模型和绑定仍走原来的详情查询。

**已经打开的旧窗口**：同一源码目录的 Editor 每次续作会重新加载 Python 工作进程。旧界面仍显示 `Review retry cost`；若旧草稿停在无任务 ID 的独立背景上，会先给出本地替代清单，不会自动批准。若有可查的 ID，则先查原任务。完成或放弃当前草稿后再重启新版 Editor，使用独立按钮。旧断点中没有保存的任务 ID 无法事后推断。

**进度和等待上限**：支持的 Python `aistudio_provider.py` 适配器在收到任务回执后显示阶段、任务 ID、服务返回的百分比和本次耗时，约每 5 秒刷新。其他 CLI 至少显示耗时，不保证提供任务 ID。`Provider timed out` 表示适配器报告超时；`Local CLI time limit reached` 表示本机进程达到上限。图片、普通模型、含绑定模型的进程上限分别为 600、900、1650 秒，含准备、轮询和下载；原任务查询及下载上限为 240 秒。这些上限不改变服务端排队时间。剩余时间不足时，工作进程会在提交下一项之前暂停，请复核剩余费用后继续。

### 摄像头与视觉交互

物理摄像头 `CameraCapture` 和场景视角 `Camera` 是不同组件。重编并重启 Editor 和 Player 后，在 `Inspector → Add Component → Vision & Interaction` 添加采集、人脸或手部追踪组件。每个场景同时启用一个采集源，多个追踪器可以复用。具体字段、坐标和推理配置见 [Vision](VISION.md#游戏运行时)。

1. 在 `Game Center` 打开工程并试玩，点 `Game` 视口上方的 `Enable camera`，首次使用需允许 macOS 摄像头权限。独立 Player 通过交互确认框授权。无授权、设备或模型时，查看采集组件的 `status`，不要把鼠标、触摸或数字键操作当作识别成功。
2. 以吹蜡烛游戏为例：确认有随人移动的镜像背景，蜡烛、火苗和 HUD 在前景。左右移动脸部或转头，确认瞄准环跟随并只选择一根。正常张嘴不应代替撅嘴；持续撅嘴约 0.6 秒熄灭选中的一根，出现白烟和彩带。松开嘴唇再换目标。测试追踪丢失、中断、全部熄灭、重新开始。
3. 点 `Stop camera` 或离开 `Game`，确认系统摄像头指示灯关闭（其他应用未使用时）。拒绝权限时验证明确提示和可选替代输入。用相同 Player 再打开独立 `.gpkg` 重复验收。

Game Agent 规划时读取 Player 反射接口，检查实际组件、追踪来源和 Lua 中读取的信号。`Verify & Cover`、自动截图和 IPC 试玩都不请求真实相机。`vision_face` 只回放**识别后的数据**，校验脚本响应和包一致性，渐变背景是测试色卡。`live_verified=false` 表示镜像、模型识别精度与真人操作尚需人工确认，即使其他玩法状态检查全部通过也是如此。

### 外部精灵图集与本地重试

Game Agent 和 Asset Hub 共用外部 PNG 处理逻辑。对于启用去底的多帧精灵，优先请求原生透明图，其次是与主体有对比的纯色底。首次下载与从草稿恢复都使用相同规则：

- 保留原生透明度。对于无透明通道、底色近似均匀的低对比图（例如烟雾、柔光），根据边缘噪声和主体与底色的色差估算透明度。所有帧共用一条映射曲线，保留帧间淡入淡出；这不能精确还原原始 Alpha。其他非标准画布沿用边缘连通去底，保留轮廓内高光。
- 标准比例横图保留原有帧位置。非标准画布按透明间隔识别横排、竖排或规则网格，估算透明度时忽略姿态内部的微小断缝。按从左到右、从上到下的顺序读帧，整组共用一个缩放比例，同一行保留相对高度，整理成每格 64×64 的透明横图。Game Agent 支持 2–8 帧动画。
- 若独立亮片、火星等小细节使分段数超出预期，只有在细节相对主体足够小、与主体之间的间隙明显小于帧间留白时，才将其与主体一起裁切，保留相对位置。不会为了凑帧数丢弃亮片或合并两个相近大小的主体。
- 要求原图有清晰间隔、每行帧数相同、总数与请求一致。主体粘连、被裁断、底色过于复杂或无法可靠分割时不猜测缺帧。最终仍检查透明边距、有效内容和帧间变化，不保证动作语义或循环衔接。

如果 PNG 已通过文件和解码检查，但本地处理或验收失败，工作进程会在工程外的临时草稿中保留当前失败项的原始 PNG 和可用的任务回执。它们不会进入 `.gpkg`。**保留当前 Editor 窗口**，点 `Check original task`，工作进程会检查素材描述和文件摘要，再在副本中重试，不重新生成图片；剩余任务仍需联网查价。确认已恢复的图片列在 `Already verified, no new charge` 下，再决定是否批准剩余任务。若仍无法验收，清单会明确显示 `New submission`，批准后才会重新提交。关闭 Editor 或放弃草稿会清理临时副本。

### 素材与视觉复核

每轮最多 8 项新素材。图片与音频合计不超过 8 MiB，最多 4 张外部图片（含概念图）；最多 3 个 GLB，每个不超过 64 MiB。精灵每帧 64×64、单行 1–8 帧，背景为不透明的 640×360 PNG，概念图是独立的 768×768 PNG。检查图片尺寸、透明边距、可见内容和多帧变化；实际文件名、帧数、单帧宽高与 GLB 动作名称会交给实现阶段。旧项目中直接引用、符合 Studio 规格的部分横向图集也可识别。程序绘图是有限的像素风素材库，不保证任意美术风格。

`Visual review` 默认关闭，需要当前模型支持图片输入，可能单独计费。只勾选这一项时，工程和独立包试玩通过后，额外发送原始需求、本次设计及一张去除元数据的 640×360 试玩截图。`Visual` 和 `Brief match` 分别估计画面质量、可见需求匹配度。任一低于 75、有具体问题且还有修复预算时，最多尝试一次定向修订，按相同操作重新试玩并复评。两项估分均不降低且至少一项提高才考虑采用，否则保留首个验证版本。审核失败显示 `Review unavailable`，未开启显示 `Not assessed`。单张图不能验证操作手感、动画过程或全部关卡，请实际试玩。

`PLAYTEST PASSED` 只表示技术检查通过。`Technical Bench` 仅在勾选四后端测试时有分数。`Local checks` 检查试玩中记录的缺字和抽样界面里的图集、按钮回退；发现缺字会阻止通过，同后端工程与包截图任一 RGB 通道平均绝对差大于 2（0–255）会提示核对。`Files & test results` 可查看具体诊断和差异。不要用技术分替代游戏完成度。

### 双帧装配复核与修复

P5-2.1 在 `Visual review` 下增加 `Compare frames & assets`，每份草稿默认关闭。勾选后替代单帧复核，复用当前 Editor 配置的图片输入模型，不另选模型。**无需打开外部素材生成**。两次复核和一次修订是上限，修订与代码、输入修复共享两次预算，可能额外计费。

1. **发送范围**：仅在工程和独立包验证通过后发送需求、设计、角色与部件等装配信息和一张去除元数据的对照图。左侧是当前回放的两帧，右侧是本轮新生成且已核对包内字节的精灵、背景、建模概念图缩略图。图集最多抽四个姿势。GLB 有主视图投影时提供两帧的屏幕矩形，不发送模型文件。高噪声图可能压缩为 256 色。旧素材可能出现在画面中，但不额外读取它们作为参考图。不发送旧轮次截图、Lua 快照或音频。摄像头场景、离线恢复及 `Verify & Cover` 不发起视觉复核。
2. **判断依据**：`scene` 评估整体构图、需求和 HUD；`A1` 等标识对应本轮视觉素材。逐帧检查重复、缺失、遮挡、朝向、比例、布局、材质、光照或外观不符。只在同一对象的两帧报告相同缺陷时尝试修复，即使总分很高。单帧异常、`uncertain`、瞬时特效或备用素材未出现均不足以单独触发修订。没有新素材时只评整体场景。模型估计不能证明遮挡、精确朝向、物理接触或操作手感。
3. **采用条件**：在单独副本中调整场景或 Lua，不重新生成素材。用原输入复测工程和独立包及保留的历史轮次。快照或本轮素材内容改变、技术检查失败、两帧中任一帧不足 16 个像素有通道差超过 4 时不复评。复评须至少消除一个双帧问题，两项总分均不下降、其他对象不新增问题或退化为不确定，才能替换草稿。超时、漏评或结果无效均保留首个通过技术检查的版本。最终仍由用户决定是否应用。

**Mac 验收**：重编 Editor 和 Player 并重启 `./build/bin/genesis_editor --backend metal --workspace agent`。勾选两项复核，按[素材装配验收](#素材装配验收)的 2D 示例执行 `Review design → Generate & Test`。对照 `Frames & assets` 中的两帧和素材编号检查画面；如果采用了修订，切换 `Before repair` 对比原版。对照图只放在草稿临时目录，不写入游戏、封面或 `.gpkg`。也可从 `Game Center → Continue editing` 修改已有投篮游戏，要求保持玩法、消除重复篮球、让篮筐面向玩家，再实际投篮检查命中判定。用上文的 3D 回归命令可离线验证重复实例修复；该测试模拟模型判断，不衡量真实模型的识别准确率。

**素材文件名**：无需在提示词里指定路径。编辑器会把模型建议的名称整理为 `audio/name.wav`、`textures/name.png` 或 `models/name.glb`，并将实际路径传给生成代码的模型。例如 `audio/ui/start sound.ogg` 会生成 `audio/start_sound.wav`。这是为新素材命名，不会转换或覆盖已有文件。若出现重名、不支持的音效预设或非法路径，编辑器会在生成素材前要求模型修正清单，最多重试两次。

### 脚本接口与本地修复

Game Agent 从当前 `GenesisPlayer` 读取反射接口。实现和修复请求会携带方法名、签名、属性类型和只读属性清单。旧草稿若只保存了 `(int) -> bool` 这样的匿名签名，或缺少 `SpriteAnimation` 的属性类型，续作时会重新读取本机接口，不必重做设计或素材。

- **鼠标**：`input.mouse` 读取游戏视口坐标。`input:button(0)` 在左键按住期间每帧为真；`input:mousePressed(0)` 和 `input:mouseReleased(0)` 分别只在按下、松开当帧为真。中键为 1，右键为 2。
- **音频**：场景使用 `"components":{"audio_player":{"stream":"audio/hit.wav"}}`。Lua 中通过 `node:get("AudioStreamPlayer")` 获取组件，用 `player:play(0)` 从头播放，不能写入只读的 `player.position`。
- **旧窗口**：若最后一步因 `input:mouseButtonDown` 或 `input:mouseDown` 报 `UNKNOWN_API`，不要切换工程、重启或手改临时文件。点 `Resume draft`，工作进程会先检查断点、文件哈希、错误行和实际绑定。能明确识别时，会在草稿中改为 `input:button`，同时修复可识别的音频重播与场景字段，再按原输入验证工程和独立包。此路径不发起模型请求，即使勾选过 `Visual review` 也不上传截图。如果本地试玩失败，会保留断点。其他错误仍走常规续作流程，可能产生模型费用。

**自动试玩坐标**：`click` 与 `drag` 的坐标是固定 640×360 试玩视口中的像素，与编辑器窗口大小无关。左上角为原点，横坐标 0–639，纵坐标 0–359。`320.0` 或 `"320"` 会直接转成整数。`{"type":"drag","x":220,"y":180,"to_x":420,"to_y":180,"frames":6}` 表示在 6 帧内按住左键从起点移到终点，下一帧松开。拖动时长为 2–180 帧，默认 6 帧，需要重新构建 `GenesisPlayer`。越界或无法无损转换时，`Playtest input repair` 只请求修正测试动作，保留游戏代码和素材。它与代码修复共用两轮自动修复机会。用完后若输入仍无效，可点 `Resume draft` 再修正一次。工程试玩与独立包回放使用同一组校验过的输入。

### 模型请求与续作

- 先做设计和素材准备。常规修改单步实现；新游戏、大型扩展或重做可拆为两步（场景与玩法、HUD 与交互）或三步（场景与实体、核心玩法、HUD 与交互）。各阶段使用最新文件，复用同一组试玩、打包和修复预算。
- 明确要求改成另一种游戏时，模型可提出 `replan`，从目标模板重建入口场景和玩法，原工程清单、存档命名空间与旧资源仍保留。审阅差异后才生效。不兼容或要更换清单里的模板类型时，请用 `New game...` 新建独立目录，避免旧工程历史和资源相互干扰。
- `Requested model` 是客户端本轮请求的模型名；流中有服务端报告的名称时改为 `Reported model`。`first text` 是收到首段可见文本的耗时，`chars` 按 Unicode 字符统计，不是 token 数。`elapsed` 是本次请求耗时，`last text` 表示上次收到正文距今多久。仅返回普通 JSON 的服务只能在整包到达时显示文本统计。
- `response.completed` 或 `[DONE]` 到达就结束流式等待，不等 HTTP 断开。只有心跳、推理事件或不完整的文字不会当作成功。`Earlier steps` 可查看较早阶段，成功后也可在 `Files & test results` 查看记录。
- 玩法实现、HUD 或代码修复时遇到可重试的通信错误，会显示 **`Resume draft`**。点击后会再次请求失败的阶段，可能再次计费；已完成的设计、素材和代码步骤无需重做。原工程变动会触发冲突检查。要修改描述，请点 `Discard draft` 后重新生成。取消、丢弃、打开其他工程或退出编辑器均会清理此临时副本；旧版已丢弃的任务无法恢复。

**模型请求失败时**：查看 `Game Agent` 或 `Output` 中的阶段、请求序号和耗时。旧版的 `HTTP 0` 表示客户端没有完成 HTTP 传输，不能据此判断额度。

- `DNS`、`Could not connect` 或 `TLS`：检查服务地址、网络、代理或证书。仅在解析域名或建立连接失败且尚未发出请求时自动重试一次；已发出请求后发生超时或断连，不自动重发。
- `waiting for the first model text`：首段文本默认等 180 秒（`GENESIS_STUDIO_FIRST_TEXT_TIMEOUT`，1–360 秒）。`idle timeout`：已有正文后连续 60 秒没有新文字（`GENESIS_STUDIO_IDLE_TIMEOUT`，1–360 秒）。心跳不会重置这两个计时器。
- `Model response timed out (total request limit)`：单次模型请求总上限默认 360 秒（`GENESIS_STUDIO_MODEL_TIMEOUT`，4–360 秒），持续有输出也受此限制。环境变量需要在启动 Editor 前设置。连接超时为 8 秒，普通工作进程总时限为 8 分钟，批准外部素材后的工作进程为 150 分钟（旧窗口仍为 60 分钟），末尾预留 5 秒保存中断进度。`HTTP 504` 是网关侧超时，本机延长等待不一定有效。
- `HTTP 401/403` 检查模型服务的凭据和访问权限；`HTTP 429` 再检查限流或额度。排查时无需提供密钥。

生成后 `GAME_DESIGN.md` 保存设计；`.studio/chat.json` 最多保留 20 轮对话与试玩输入；`.studio/preview.png` 为试玩截图；`.studio/undo.json` 指向可撤销及可重做的增量备份。`packages/studio-verified.gpkg` 是独立回放通过的包。外部改动或离线调参后，要重新执行 `Verify & Cover` 才能更新这份快照。

## Game Center

用 `./build/bin/genesis_editor --backend metal --workspace center` 启动，或点顶部 `Game Center`。

- 默认扫描 `~/GenesisGames`、仓库 `games/` 下的示例和内置 `assets/packages`，还会显示最近打开的场景和包。工程在其他位置时，点 `Folders`，输入工程或集合目录，点 `Scan`；`Reset` 移除额外目录，不删除文件。`Refresh` 重扫。交互式编辑器将路径和最近记录保存在 `~/.config/genesis-render/game-center.json`，不会搬移工程。
- **试玩原生 3D 示例**：搜索 [Ion Overpass](ION_OVERPASS.md)，点 `Preview`，点击 `START RUN` 起跑。它是 `games/ion_overpass` 下的标准工程，不是 `Local templates` 生成器。`Continue editing` 直接编辑源工程，想保留原版请先复制。工程中 `input_actions` 显式声明 `escape` 或 `esc` 时，独立 Player 把按键交给游戏；未声明时仍按 Esc 退出。通过 Editor 导出标准工程入口场景时，会一并写入单场景清单、按键与存档命名空间。
- 按标题、模板或路径搜索，按最近使用或名称排序。`All games` 中自动验证包跟源工程合并显示；切换 `Packages` 可找到独立的 `.gpkg`。`Projects` 只看源工程。无法打开的条目会标注原因。
- `Preview` 打开工程并切到 `Game`，`Continue editing`（窄卡片为 `Edit`）继续编辑。`Preview package` 在编辑器中预览场景包；没有场景的内置运行包用 `Open in Player` 打开单独的 Player 窗口。只运行可信的游戏。
- **[网页导出](P33_WEB.md)**：保存后点卡片 `Export Web...`（窄卡片为 `Web...`），确认输出目录，点 `Export Web`。完成后点 `Preview in browser`，用支持 WebGPU 的浏览器试玩。点 `Stop preview` 停止本机服务，再切换游戏。首次需要 `bash scripts/build_web_player.sh` 构建通用运行时。
- **[移动端导出](P31_MOBILE.md)**：保存后点卡片的 `Export mobile...`，选择 Android APK、iOS Simulator 或 iOS device，按需设置名称、应用 ID、图标和画质。`Build only` 不操作设备；Android 和已启动的模拟器另有 `Build and install...`，必须二次确认，覆盖安装需相同应用 ID 和签名。默认产物位于 `~/GenesisExports/`。选择工程导出磁盘上已保存的版本；从 `Packages` 导出的是包内快照。
- **[移动签名发布](P34_RELEASE.md)**：同一弹窗选择 `Android AAB (signed)` 或 `iOS IPA (signed)`，填写发布信息和外部签名配置文件路径。核对后点 `Confirm build and sign`；只有验签成功才显示成功，不会安装、上传或自动选证书。
- **试玩暂停**：从 `Game` 切到其他工作区，编辑器冻结该游戏的运行时间、脚本、物理、动画、粒子和混音。视口仍能刷新编辑和截图。返回 `Game` 从原位置继续，不补算离开期间的时间，不改写游戏原有的暂停、禁用或 VFX 时间轴状态。打开另一款游戏会清理上一款的声音和待切场景请求。普通场景编辑和独立 Player 不受此工作区暂停控制。
- **在 Mac 上复验**：从 `Preview` 进入游戏，触发一次短音效后松开按键，等待几秒确认没有重播。让刚体运动并播放背景音乐，切到 `Game Center`、`AI Game Studio` 或 `3D` 停留几秒，确认静音且刚体和动画停在原处。返回 `Game` 检查运动和音乐续播。游戏内先暂停后重复切换，确认暂停设置仍保留。
- **给旧工程补封面**：打开已保存的标准 Lua 工程，进入 `Game Agent → Verify & Cover → Apply & Play`。不需要模型，需要 Python 和 Player。若产物已是最新，点 `Done` 即可。也可在工程根目录放置 `preview.png` 或 `cover.png`，或在游戏包旁放同名 `.png`。优先使用 `.studio/preview.png`，没有封面时显示分类插画。浏览列表本身不会执行游戏脚本。

## Local templates

启动 `./build/bin/genesis_editor --backend metal --workspace studio` 或点击 `AI Game Studio → Local templates`。

1. 如果当前场景有未保存的改动，先按 `Cmd+S` 保存。新建时填写 `Project name`，例如 `NeonDrift`。默认位置为 `~/GenesisGames/NeonDrift`，目标目录必须尚不存在。
2. 输入“做一个赛博霓虹弹幕躲避游戏，速度 1.25，每秒奖励 15 分”，按回车或点 `Apply prompt`。检查选中了 `Neon Dodge`、`neon`、`1.25x` 和 `15 pts`。也可直接点模板卡片并拖动滑块。
3. 点 `Create & Play`，编辑器切到新工程的 `Game`。按空格或点击 `Start`，用 WASD 或方向键躲避。存活一秒加 15 分，碰撞后显示结算，再按空格重开。
4. 回到 `AI Game Studio`，输入“改成海洋主题，慢一点，难度 0.75”，点 `Apply prompt`。此时只改草稿，速度应为 `1.00x`，奖励仍为 15。点 `Update & Play` 写入配置并从已保存场景重新开始；`Reset draft` 放弃草稿。要换游戏类型，请点 `New game...`，使用新目录。
5. 按 `Cmd+E` 或点 `Export .gpkg`，确认路径后选择 `Export & Verify .gpkg`。默认路径是 `<工程>/packages/<目录名>.gpkg`。未应用的描述或参数不会写入包，先更新或重置草稿。

用 Demo 独立打开导出的包，核对主题、移动、计分和重开：

```bash
./build/bin/genesis_demo --backend metal --scene package \
  --package "$HOME/GenesisGames/NeonDrift/packages/NeonDrift.gpkg" \
  --width 640 --height 360 --no-ui
```

## 模板与参数

Editor 内嵌与 CLI、MCP、Game Agent 相同的 [`catalog.json`](../tools/game_templates/catalog.json)。新建 Lua 工程只复制模板声明的模块及显式选装项，旧游戏不自动迁移。`Local templates` 的 `Template modules` 展示模板默认依赖，不是用户修改后工程的实时依赖扫描。

- `2d_top_down` · **Neon Dodge**：空格开始或重开，WASD / 方向键移动。难度影响波次间隔和来袭速度，按存活秒数计分。
- `2d_arcade` · **Arcade**：空格开始，WASD / 方向键收集目标。难度影响目标大小和拾取范围。
- `2d_platformer` · **Platformer**：空格开始，A/D 或左右键移动，空格、W 或上键跳跃。捡金币并到达出口。创建时从 `assets/studio/platformer/` 复制配套图集、背景和音频。
- `2d_ui_card` · **Card Duel**：点 `Start Duel`，用攻击、防御、治疗卡对战，按住空格也可连续攻击。速度影响自动出牌间隔，难度影响对手生命，胜利后获得奖励。
- `3d_physics_arcade` · **3D Arcade**：A/D 或左右键控制方块，在左上角指示条的移动区域内按空格跳跃得分。
- `2d_reflex` · **Signal Rush**：点 `Start` 或按空格开局，点亮起的方块或按数字键 1–4。命中后目标切换，时限逐渐缩短。默认命中 10 次胜利，难度调整目标数，速度调整时限。
- `2d_memory` · **Echo Circuit**：`WATCH` 期间只观察，`YOUR TURN` 时按顺序点击或按数字键 1–4。每轮成功追加一个信号，错误时重播本轮。默认完成 5 轮胜利，难度调整轮数，速度调整演示节奏和答题时限。

两个新模板均为 Lua 游戏。开局 3 条命，点错或超时扣 1 条并清空连击。连续命中奖励逐次累加到 5 倍，结算时保存最高分。重试会换序列；同一随机种子和相同重试次数下可重复回放。

`Palette` 支持 `neon`、`ocean`、`sunset`、`forest`。`Speed` 和 `Difficulty` 范围均为 0.5–2 倍，`Reward` 为 1–100 的整数。离线模式识别中英文关键词、相对变化和明确数值；没有识别到变化时会保留当前设置。

`Apply prompt` 只预览参数。如果要求超出参数范围，界面会明确提示没有变化，描述会保留，可直接切到 `Game Agent` 再点 `Review design`。模型不可用时会显示错误，不会把原模板当成生成结果。

### 复用玩法模块

`python3 tools/genesis_cli.py templates --json` 和 MCP `genesis_list_templates` 提供清单。新建其他 Lua 工程时可重复指定 `--module`，或向 MCP `genesis_init_project` 传 `modules` 数组。例如：

```bash
python3 tools/genesis_cli.py init build/combo-demo --archetype 2d_arcade --module round --module pattern
```

`--module` 只安装脚本，不会自动改变规则。脚本都在 `scripts/lib/` 中，通过字面量 `require("lib.round")` 引用，不依赖原仓库路径：

- `round.new(goal, lives, points)` 创建独立回合。`:hit()` 增加命中数和连击、返回本次奖励；`:miss()` 扣命；`:arm(seconds)` 设置时限，`:tick(dt)` 到期时自动扣命且只返回一次 `true`，不要再调用 `:miss()`。`:reset()` 清空本局，`phase` 为 `play`、`victory` 或 `defeat`。
- `pattern.new(seed, count):next()` 返回从 1 开始的编号。保留实例逐次取值，保证相邻编号不相同，不改变全局随机数。
- `pads.draw(theme, lit, enabled)` 在 `game_ui:begin()` 后绘制四键面板。传入主题、亮起的编号或 `nil`、是否允许输入，返回本帧选择或 `nil`。可搭配 `palette`、`pads.header` 和 `pads.menu`。

Game Agent 的设计阶段可提出 `reuse_modules`。`Review design` 会列出基础模板和额外模块。内置脚本先进入私有草稿，已有同名自定义脚本有冲突时停止。生成、应用后的 `Verify & Cover` 和保留旧检查的增量修改都会检查额外模块是否被场景可达的 Lua 引用。引用不能证明玩法正确，还需配套操作和快照断言。

**Mac 验收**：重编后用 `./build/bin/genesis_editor --backend metal --workspace studio` 启动。选 `Local templates`，输入“海洋反应训练，每次奖励12分”，点 `Apply prompt`，确认选中 Signal Rush，检查模块后创建。首次连中两个应为 36 分。故意超时检查扣命，重试检查分数清零。另建“日落序列记忆游戏”，确认演示阶段按键不计分，成功后序列增长。分别导出 `.gpkg`，用 Player 打开检查结果。

**无需模型费用的复验**：

```bash
python3 -B tools/test_game_templates.py
PYTHONPATH=tools GENESIS_STUDIO_GPU=metal SDL_AUDIODRIVER=dummy python3 -B -m unittest test_studio_catalog
SDL_AUDIODRIVER=dummy python3 -B tools/test_editor_game_studio.py --games 2d_reflex 2d_memory --backends metal,gl,vulkan,webgpu
```

第二项使用固定模型回复，给 Arcade 安装 `round`，连续拾取两次应得 30 分；最后一项用真实 Editor 创建工程并导出，移走源目录后用独立包验证完整胜负流程。

## 继续编辑与打包

保留源工程。通过 `Scene` 菜单或下面的命令打开 `scenes/main.scene.json`，即可回到 `AI Game Studio` 调参。`.gpkg` 是运行包，不能代替包含工程清单的源目录。

```bash
./build/bin/genesis_editor --backend metal \
  --scene "$HOME/GenesisGames/NeonDrift/scenes/main.scene.json" --workspace studio
```

- `genesis.project.json` 记录入口、输入映射和存档命名空间。脚本与导出包使用同一个存档标识。
- `scenes/main.scene.json` 和 `scripts/main.lua` 可手动扩展。调参时只替换 `scripts/lib/studio.lua`，不会重写场景或主脚本。手动改动配置文件会使 Studio 拒绝覆盖，建议把自定义逻辑放在其他模块中。
- 脚本入口放在工程的 `scripts/` 下。导出器跟踪静态依赖，例如 `require("lib.palette")`、`"textures/hero_sheet.png"` 和 `"audio/jump.wav"`。缺失文件或动态拼接的 `require` 会导致导出失败；动态拼接的纹理、音频路径不能自动收集。

## 命令行与回归测试

`--workspace studio` 只打开工作区。`--new-game` 直接生成工程并启动试玩，可配 `--game-prompt` 离线解析描述。`--game-template` 显式指定模板时，描述只调整参数。下面的命令需要一个未使用过的工程目录：

```bash
./build/bin/genesis_editor --backend metal \
  --new-game "$HOME/GenesisGames/ForestRun" --game-template 2d_platformer \
  --game-prompt "森林主题，速度 1.5，每个金币 20 分" \
  --headless --frames 15 --export-package "$HOME/GenesisGames/ForestRun.gpkg"
```

在启用了四种原生后端和 libcurl 的 Mac 构建上运行。如果按前文创建了虚拟环境，先执行 `source .venv/bin/activate`：

```bash
./build/bin/genesis_studio_tests
./build/bin/genesis_editor_tests
./build/bin/genesis_game_library_tests
./build/bin/genesis_agent_tests
./build/bin/genesis_tests --filter dynamic_font --all-backends
./build/bin/genesis_tests --filter stage3_game_ui --backend metal
./build/bin/genesis_tests --filter stage3_game_ui --all-backends
GENESIS_STUDIO_GPU=metal GENESIS_STUDIO_TEST_BACKEND=metal \
  python3 -B -W error::ResourceWarning -m unittest discover -s tools -p 'test_studio_*.py' -v
python3 -B tools/test_game_templates.py
python3 -B tools/test_stage3_mcp_and_templates.py
python3 -B tools/test_editor_game_studio.py --backends metal,gl,vulkan,webgpu
```

`genesis_agent_tests` 默认使用本地模拟的模型回答和真实的 Skill、CLI、MCP、Player，故意使用错误 API 检验修复，再检查两轮编辑、冲突拦截、恢复和离线验证。`test_studio_checks.py` 的 GPU 用例会在 `127.0.0.1` 临时启动模拟服务，覆盖普通 JSON、完成后不关闭 HTTP 的分块流、超时、截断和手动续作，并在真实 Player 中断言每秒奖励 17 分。素材测试使用模拟 CLI、仓库自带 GLB 和临时工程，验证报价变化、重试、装配、动作切换和独立包，不验证远端账户或实际生成质量。

**可选的真实模型验收（会消耗模型额度）**：确认服务配置及数据发送范围后，单独执行 `./build/bin/genesis_agent_tests --live-model`。仅以新建的临时工程测试，将固定的 17 分小游戏需求、工作流、模板、反射 API 及必要诊断发给已配置的模型，不读取你已有的游戏。必须实际改变得分并通过试玩、截图和包回放才算成功；不会自动切到离线模板，也不发布草稿。

最后一项用第一个后端启动 Editor，从五条中文描述创建并导出游戏。测试移走源工程，用独立的 Player 在空资产目录下加载 `.gpkg`，模拟按键或点击，检查游戏状态和非空截图。这里的 `webgpu` 是原生后端，不是浏览器测试。
