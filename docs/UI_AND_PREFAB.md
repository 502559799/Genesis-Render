# UI 布局、控件与 Prefab 验收说明

[Command Deck 示例场景](../assets/scenes/ui_prefab_studio.scene.json)展示了响应式 ECS UI 布局、7 种交互与展示控件、硬件 Scissor 裁剪滚动容器，以及两个可复用 Prefab（[stat_card.prefab.json](../assets/prefabs/stat_card.prefab.json)、[mission_row.prefab.json](../assets/prefabs/mission_row.prefab.json)）的静态覆盖与运行时动态生成。业务逻辑位于[ui_prefab_studio.lua](../assets/scripts/ui_prefab_studio.lua)。

## 人工验收步骤

从仓库根目录启动 Editor：

```sh
build/bin/genesis_editor --backend metal --workspace game --scene assets/scenes/ui_prefab_studio.scene.json
```

1. **控件交互与响应式布局（Game 工作区）**：
   - 在左侧 `SquadInput` 点击输入新队名并按回车，检查右上角 `HeaderBadge` 同步更新。
   - 拖动 `Reactor Power (%)` 滑条，切换 `Shield Overdrive` 与 `Reactor +15% Boost` 开关，检查右侧三张 `StatCard` 数值和进度条实时联动。
   - 点击 `+ Spawn Mission Prefab` 动态生成新任务行；在右侧 `MISSION QUEUE` 上滚动鼠标滚轮，检查内容按容器内边距严格裁剪且滚动条联动。
   - 点击任意任务行的 `+25%` 推进进度直至变为 `DONE`，点击 `Reset Deck` 验证状态复位。
   - 拖动 Editor 面板边界改变 Game 视口宽度，检查卡片与任务行自适应伸缩无右侧溢出。
2. **2D 视口预览与 Prefab 编辑（2D 工作区）**：
   - 切换到 `2D`，检查 `1280×720` 设计框内完整渲染出布局树；选中 `CardReactor`（Scene 树带 `[Prefab]` 蓝字标记），在 Inspector 查看 `PrefabInstance` 的 `Source` 和 `Overrides` 计数。
   - 修改 `CardReactor` 的背景色后点击 `Apply to Prefab`，检查 `CardShield` 和 `CardUplink` 自动继承新背景色，同时保留各自的标题与数值覆盖。
   - 点击 `Revert` 可恢复模板默认；点击 `Unpack` 可解包为普通节点；右键任意节点选择 `Save as Prefab...` 可存为 `assets/prefabs/<name>.prefab.json`，在 FileSystem 双击 `.prefab.json` 可再次实例化。
3. **`.gpkg` 导出与独立 Player 验证**：

```sh
build/bin/genesis_editor --headless --backend metal --workspace 2d \
  --scene assets/scenes/ui_prefab_studio.scene.json --frames 1 --export-package /tmp/ui_prefab_studio.gpkg
build/bin/genesis_player --backend metal --package /tmp/ui_prefab_studio.gpkg
```

检查导出的 `.gpkg` 在独立 Player 中无需源码目录即可运行，包含静态引用与脚本动态生成的 `.prefab.json`，并可重新导入 Editor 继续编辑。

## 组件与格式说明

| 组件 / 资产 | 说明与边界 |
|---|---|
| `components.ui_layout` (`UILayout`) | 支持 `anchor_min / anchor_max`、`pivot`、`offset / max_offset`、`size`、`layout`（`free / vertical / horizontal / grid`）、`align`（`start / center / end / stretch`）、`padding`、`spacing`、`columns`、`flex_grow`、`clip_children`、`scrollable`、`z_index`、`visible`。输入在 ECS order `45`（脚本前）同帧响应，布局与绘制在 order `96`（脚本后）通过四后端统一 `CommandBuffer::setScissor` 裁剪输出到 Overlay 层。 |
| `components.ui_widget` (`UIWidget`) | 支持 `panel`、`label`、`button`、`image`、`progress_bar`、`toggle`、`slider`、`text_input` 8 种控件，含悬停/按下/聚焦/拖拽反馈、`step` 步进、UTF-8 输入与退格删除，并自动接入 `genesis_player --playtest-ipc` 的 `ui_widgets` 检查与 `click_button`。 |
| `.prefab.json` 与 `PrefabInstance` | 复用 Schema v2 的 `materials` / `entities` 结构，通过 `prefab_version: 1` 标识。场景仅保存根节点 `"prefab": {"source", "overrides"}` 而不重复内联 Prefab 子节点，支持按成员本地路径记录最小差异覆盖、写回并同步同源实例、还原、解包，以及最多 16 层嵌套与循环引用拦截。`PackageExporter` 自动递归收集场景和脚本中引用的 `.prefab.json` 及其内部依赖。 |

## Lua 接口

UI 查询接口的第一个参数支持实体 ID 或控件 `id` / 节点名字符串：

- `genesis.ui_clicked(target)` / `ui_hovered(target)` / `ui_changed(target)` / `ui_submitted(target)`
- `genesis.ui_checked(target[, bool])` / `ui_value(target[, num])` / `ui_text(target[, str])` / `ui_visible(target[, bool])`
- `genesis.ui_scroll(target[, scroll_y]) -> scroll_y, content_height` / `ui_rect(target) -> x, y, w, h`
- `genesis.spawn_prefab(path[, parent[, name[, overrides]]]) -> root_id`
- `genesis.prefab_child(root, local_path) -> child_id`

## 当前范围限制

- 暂不含多行富文本编辑、IME 候选框定位、拖拽排序列表和水平滚动条；`TextInput` 当前为单行 UTF-8 输入。
- 暂不含在 Prefab 实例上直接删除模板已有子节点的「删除覆盖（removed_nodes）」记录，目前覆盖记录面向组件与变换属性修改，新增自定义子节点会以普通子节点附挂保留。

## 自动验证命令

```sh
build/bin/genesis_tests --all-backends --filter ui_prefab
build/bin/genesis_editor_tests
```
