# M1-4 材质节点编辑器与 Shader 表达式

材质节点控制一个材质表面上每个像素的底色、发光、粗糙度和金属度。适合制作护盾边缘光、流动花纹、扫描线或随时间变化的表面。需要调整整帧的渲染顺序和后处理时，使用顶部 **Pipeline**。仅需固定颜色或调节清漆等参数时，可以直接使用 Inspector 中的原有材质属性。

## 在 Editor 中验收

[示例场景](../assets/scenes/material_graph_lab.scene.json) 使用原生网格、材质、灯光、相机和 HDR 环境，无脚本。用仓库根目录下的构建启动，非 macOS 平台可将 `metal` 换为本机支持的后端。

```sh
cmake --build build --target GenesisEditor GenesisPlayer GenesisTests GenesisEditorTests GenesisMaterialGraphTests -j 6
./build/bin/genesis_editor --assets assets --backend metal --workspace game --scene assets/scenes/material_graph_lab.scene.json
```

选中场景树的球体，在右侧 **MeshInstance3D → Open Material Graph** 打开底部面板。启动示例时默认选中第一个带图的材质。按 **Fit** 可以重新居中，拖空白处平移，滚轮缩放。选中卡片在底部编辑参数。节点说明可通过悬停或 **Help** 查看。

### 联合验收

1. 打开上面的示例，选 **01 / Polar rim**。在材质图中点击 **Fresnel rim** 卡片，再勾选底部 **Preview node**。球体应显示从黑色中心向白色边缘过渡的灰度。依次点击 **Expression**、**Color**、**Multiply**，观察边缘宽度变化、整球青色和青色边缘。取消勾选，原有光照与高光恢复。
2. 切到 **Pipeline**，将 **Render path** 改为 **Visual graph**，点击 **Preset → Material glow (Scene + Bloom + ACES)**。上方可见四个 Pass，下方材质图仍可编辑。打开 **Thumbnails**，观察 **Scene Geometry** 的场景、**Soft-Knee Bloom** 提取的亮部、**HDR Composite & Tonemap** 合成结果和 **Viewport Output**。右键输出端口可放大查看，取消 **Pass inspector** 回到画布。全局设置位于可滚动的 **Renderer settings**。
3. 右键断开 **HDR Composite → Bloom Glow** 输入，左球表面的青色保留，轮廓外的光晕消失。打开材质图或 Inspector 的 **Pass details**，应提示当前没有合成光晕。拖动空输入到 Bloom 的输出重新接线。将 Bloom 强度设为 0，检查零权重提示。恢复强度后查看 **Game** 的最终画面。
4. 将 **Scene Geometry → Shading** 设为 **Unlit**，选 **02 / Tidal opal**，确认材质为 **Renderer Default**。**Pass details** 会显示继承的 Unlit，并标明粗糙度和金属度输出被忽略。显式指定 PBR 后恢复光照。多个有效的 Scene Geometry 会按执行顺序逐个列出，并标记被图层过滤的材质。独立的 **3D** 编辑相机沿用渲染器默认着色，最终场景以 **Game** 为准。
5. 选左球并设为 **Renderer Default**，保持不透明混合，调整 Transmission。在 Unlit 下没有透射背景复制，切回 PBR 后玻璃效果恢复。显式透明和叠加混合仍走透明队列。多个 Scene Geometry 共用首次收集的网格和可合批对象。只有继承的透射材质跨越明暗着色模式时，才需要按另一种模式重排常规绘制队列。主统计和共享阴影输入采用第一个有效几何 Pass。

**节点预览范围**　图需启用并至少连接一个 Surface 输出，可预览图中任意节点，包括未接到 Surface 的分支。预览只编译所选节点的依赖，在现有模型上把正 RGB 值作为无光照颜色显示。负值显示为黑色，曝光、色调映射和后处理仍会作用于结果。共享材质的所有引用同步预览。取消勾选、切换材质或隐藏面板均会退出。预览不会写入场景、材质、撤销记录或导出的包。Hybrid Ray Query 只使用基础材质参数，Cloth、Subsurface 和 [Surface FX](M33_SURFACE_FX.md) 旁路材质图。

**旧场景的亮度**　Visual graph 的 HDR Composite 已完成色调映射，输出仍是线性颜色。此前这条路径漏掉了显示 Gamma。现在 Viewport Output 对线性颜色执行一次 Gamma 编码，已编码的光追图像和独立自定义图像保持原样。曾经手工补偿亮度的旧图可能看起来更亮，可将 Viewport Output 的 Gamma 设为 1 对照旧效果，再调整曝光。Scene Geometry 的 HDR 预览使用独立的亮度压缩，合成后的线性颜色预览采用输出 Gamma。

### 用鼠标改线

节点右上角圆点是输出，左侧圆点和旁边的名称是输入。鼠标移到连线或端口时会出现手形光标和操作提示。

| 目的 | 鼠标操作 |
|---|---|
| 新建连接或增加分支 | 从输出拖到输入，也可以从空输入反向拖到输出 |
| 改变去向 | 抓住已有连线的中段或已连接的输入，拖到另一个输入。比如把左球的 **Emission** 拖到 **Base Color**，青色会改为参与底色光照 |
| 改变来源 | 抓住已有连线或输入，拖到另一个节点的输出 |
| 断开一条线 | 右键点连线或输入。同一输出的其他分支保留 |
| 取消 | 放到空白处或按 Esc，原连接保留 |

每个输入只接收一个来源。拖到已占用的输入会替换原有连接，撤销一次即可还原本次改线。形成循环或超出指令预算的连接会被拒绝，面板显示原因。

| 球体 | 节点如何工作 | 验收操作与预期 |
|---|---|---|
| 左侧 01 / Polar rim | 掠射角越大，Fresnel rim 越亮。Expression 平方后乘以青色，接入 Emission | 关闭 **Enabled**，青色边缘消失，深蓝底色和高光保留。重新启用后光环恢复 |
| 中间 02 / Tidal opal | UV 和时间生成一个波形，同时驱动紫金混色与粗糙度 | 右键断开 Surface 的 Roughness 输入，花纹继续流动，高光改用 Inspector 的固定粗糙度。撤销恢复 |
| 右侧 03 / Circuit | 横纹遮罩改变金属度，再乘上移动的亮度和绿色，驱动发光 | 断开 Emission，扫光消失，金属反射的横纹仍在。再断开 Metallic 后恢复原材质 |

1. 选左球，右键 **Surface → Emission** 的圆点。指令数从 6 降为 0。拖动 **Multiply** 右上圆点到该输入，恢复发光。试一下撤销和重做。
2. 选中左球的 **Expression**，把 `a * a * 2.5` 改为 `a * 0.35`，按 **Apply** 或回车。最外圈变暗，亮度过渡更平缓。再输入 `sin(` 并应用，面板应报错，保留刚才有效的材质和历史记录。改回合法表达式即可。
3. 在普通 Lit 网格上点 **Rim glow** 使用模板，或选 **Empty graph → + Node** 从空图搭建。把 **Color** 接入 **Base Color**，调节颜色即可预览。可在 **Graph...** 复制、粘贴或移除整张图。移除单个节点时会一并清除引用它的连线。
4. 编辑共享材质会影响所有使用者。需要隔离时先点 **Make Unique**。导入模型默认使用自己的子网格材质。**Override all slots** 会用首个子网格的材质副本覆盖所有槽，多材质模型请留意这一点。
5. 另存场景或导出 `.gpkg` 后重新打开，确认公式、连线、布局及启用状态保留。示例包可以直接用同版本 Player 加载。

## 表达式和数据

图保存在场景的 `materials[].graph` 或 `material_files` 引用的材质文档中。旧材质不需要添加字段。下面是一个可放入材质对象的 `graph` 值。它读取带贴图的原始底色，让边缘发光随时间起伏。

```json
{
  "version": 1,
  "enabled": true,
  "nodes": [
    {"id": 1, "op": "rim", "position": [0, 0]},
    {"id": 2, "op": "expression", "position": [190, 0], "inputs": [1, 0],
     "expression": "base * a * a * (1 + sin(time * 3))"}
  ],
  "outputs": {"emissive": 2},
  "output_position": [390, 0]
}
```

- 27 种节点共用[操作表与编译器](../src/genesis/renderer/material_graph.cpp)。每条连线传递线性 RGB，数字广播到三个通道。表达式里的 `a`、`b` 读取对应输入，未连时为零。Surface 未连接的输出则保留原材质在该通道的采样结果。
- 可直接读取 `base`、`emission`、`roughness`、`metallic`、`u`、`v`、`time`、`rim`、`normal`、`position`。时间单位为秒，法线和位置位于世界空间，UV 使用材质变换后的 UV0。所有输入都读取节点计算前的值。
- 支持括号、负号、四则运算、`sin`、`abs`、`fract`、`saturate`、`mix`、`step`、`dot` 和 `red/green/blue`。正弦使用弧度。除零得到零，极小非零分母按绝对值至少 0.00001 计算。数值节点和中间结果限制在 ±65504。
- 输出名为 `base_color`、`emissive`、`roughness`、`metallic`。底色限制到 0–1，发光允许高于 1。粗糙度和金属度取红通道并限制到 0–1。透明度与裁剪沿用原材质。Unlit 使用底色与发光，Cloth、Subsurface 和 Surface FX 旁路整张图。
- 每图最多 32 个节点，每个表达式最多 256 字节、24 层嵌套。编译器先检查所有节点，拒绝非法输入、循环和缺失引用，再从输出裁剪未使用的计算，合并相同子表达式。最终上限为 24 条指令，含常量与输入读取。面板的 ops 数表示连接后的指令数，关闭 **Enabled** 时保留该数值，绘制跳过整张图。

## 运行路径与适用范围

[Editor 面板](../editor/ui/material_graph_panel.cpp) 复用材质、快照和撤销系统。[场景加载器](../src/genesis/scene/scene_loader.cpp) 在修改场景前校验材质图。编辑成功后按材质替换只读程序，克隆可以共享旧程序。运行时无需逐帧解析公式或重建 Shader。导出的是图文档，加载时重新编译，包中无需携带各后端代码。新 Editor 导出包在原 GENPKG01 格式中声明 `genesis.editor_scene` 和依赖清单，校验规则见[资源包说明](ASSET_PACKAGES.md)。

[片元程序](../src/genesis/renderer/shaders/common/material_graph.h) 在基础贴图、法线和视线计算后、光照前执行，继续使用 [M1-2 光照](M12_MATERIALS.md) 和 [M1-3 扩展贴图](M13_GLTF.md)。节点和表达式使用同一个预烘焙着色器变体，在四个后端执行相同的有限指令。当前扩展范围是逐像素表面表达式，未提供任意 GLSL、顶点变形、自定义纹理采样槽或全屏 Pass。

普通材质和扩展贴图材质保留 128、176 字节的材质常量块。启用并连接输出的图使用 576 字节，复用现有扩展材质布局和逐帧缓冲区。关闭图或断开所有输出时回到原有材质路径。启用图的网格使用常规绘制，GPU Driven 和 Meshlet 会回退。性能取决于可见像素、覆盖次数和指令数。大量实例、近景大面积表面和多层透明效果需单独评估。

## 验证与复测

在已启用四后端的桌面构建上使用以下命令。单后端机器可将回归工具的 `--all-backends` 改为 `--backend metal` 等可用后端。已有录制目录再次测量时使用 `compare`。Python 依赖和各后端计时范围见 [P6-1](P61_REGRESSION.md)。

```sh
./build/bin/genesis_tests --all-backends --filter m14
./build/bin/genesis_tests --all-backends --filter pipeline_graph
./build/bin/genesis_tests --all-backends --filter pipeline_inspector
ctest --test-dir build -R '^genesis_(material_graph|editor)_tests$' --output-on-failure
python3 -B tools/test_game_packages.py
mkdir -p build/graph-lab
./build/bin/genesis_editor --assets assets --backend metal --workspace game --headless \
  --scene assets/scenes/material_graph_lab.scene.json --export-package build/graph-lab/MaterialGraph.gpkg
python3 -B tools/genesis_pack.py validate build/graph-lab/MaterialGraph.gpkg
python3 -B tools/genesis_regression.py record assets/scenes/material_graph_lab.scene.json \
  --out build/graph-lab/scene --all-backends --warmup 30 --samples 90
python3 -B tools/genesis_regression.py record build/graph-lab/MaterialGraph.gpkg \
  --out build/graph-lab/package --all-backends --warmup 30 --samples 90
```

本轮 Apple M4 Max 实测，960 × 540，固定步长 1/60 秒，第 121 帧。OpenGL、Vulkan、Metal、原生 WebGPU 均非黑屏。每个后端的源场景和导出包截图 RGB 逐像素一致。后三个后端与 OpenGL 的 SSIM 均约 0.99999988，最大单通道差值为 1/255。另用 Chrome WebGPU 加载同一个包，采集 90 帧，帧间隔中位数和 P95 均约 16.7 ms，受刷新节奏限制。

[引擎测试](../tests/test_m14_material_graph.cpp) 四后端共 790 项检查，覆盖图编译、材质切换、贴图、透射、分层、多个几何 Pass、节点预览及退出恢复。管线图与 Pass 预览另通过 169 和 800 项检查。三组均无跳过。[面板测试](../editor/tests/test_material_graph.cpp) 在无窗口 ImGui 中模拟双向连线、拖动已有曲线、改变来源和去向、右键断开、取消、缩放命中、非法环路保护、公式编辑与撤销重做。[Editor 测试](../editor/tests/test_editor_core_and_package.cpp) 覆盖编辑后的组件快照、场景保存、无效图打开保护、导出分离材质文件和解包重载。另复测 M1-2、M1-3、animation3d、P1-3、P1-5、P1-6 和七组 CTest。

### 联合回归结果

Apple M4 Max 桌面环境下，单球测试使用 256 × 256、Metal、Visual graph 和固定步长。继承 Unlit 且 Transmission 为 0.8 的材质每帧绘制次数从 5 次降至 4 次，与显式 Unlit 的 RGB 逐像素一致。关闭材质图后同一检查仍通过。开启 Material glow 的三球示例在 960 × 540 预热 12 帧、采样 24 帧，OpenGL、Vulkan、Metal、原生 WebGPU 均为 18 次绘制。同后端场景和导出包第 37 帧 RGB 完全一致，后三个后端相对 OpenGL 的最大单通道误差为 1/255。此轮未测浏览器或移动设备。

### 节点开销

仅改变三个球的 `graph.enabled`，使用相同的 Metal Player、相机、几何、环境和分辨率。每种条件各跑四轮，轮流交换先后顺序，每轮预热 60 帧、采集 240 帧。表中为四轮各自分位数的中位数，单位为毫秒。计时覆盖整帧 GPU 工作。所有条件均为 14 次绘制、30,276 个三角形。

| 分辨率 | 关闭 P50 | 开启 P50 | P50 增量 | 关闭 P95 | 开启 P95 |
|---|---:|---:|---:|---:|---:|
| 960 × 540 | 0.126 | 0.335 | 0.208 | 0.172 | 0.445 |
| 1920 × 1080 | 0.221 | 0.636 | 0.415 | 0.290 | 0.741 |

增量使用未舍入的原始值计算。分开处理输入读取与数学操作、直接复用上一条结果后，1080p 开启节点的整帧 GPU P50 从本轮初版 1.202 ms 降至 0.636 ms。两档分辨率下优化前后的同帧 RGB 均一致。此处只代表这个场景的桌面表现，尚未测量 Android 或 iOS 真机的耗时、功耗和持续帧率。

复测单轮 1080p 的命令如下，另测 540p 时同时修改分辨率和输出目录。

```sh
python3 - <<'PY'
import json
from pathlib import Path
scene = json.loads(Path("assets/scenes/material_graph_lab.scene.json").read_text())
for material in scene["materials"]:
    if "graph" in material:
        material["graph"]["enabled"] = False
Path("build/graph-lab/plain.scene.json").write_text(json.dumps(scene))
PY
python3 -B tools/genesis_regression.py record build/graph-lab/plain.scene.json --assets assets \
  --out build/graph-lab/off --backend metal --width 1920 --height 1080 --warmup 60 --samples 240
python3 -B tools/genesis_regression.py record assets/scenes/material_graph_lab.scene.json --assets assets \
  --out build/graph-lab/on --backend metal --width 1920 --height 1080 --warmup 60 --samples 240
```
