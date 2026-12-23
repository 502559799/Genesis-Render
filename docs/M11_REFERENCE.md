# M1-1 标准画质与性能基准

本项建立三套渲染器共享的测试输入，记录当前画质差距。后续修改材质、导入器或移动渲染路径时，可用同一份场景包复测 Genesis，再用浏览器对照图检查改动落在哪些像素上。

## 人工验收

1. 用浏览器打开一次成功采集生成的 `build/reference/run-*/index.html`。报告可离线查看，复制时保留整个目录。依次选择 **头盔、材质展廊、汽车、角色**，确认三张原图都能点开放大。
2. 在 **材质展廊** 中拖动分割线穿过左起第二颗球。左侧是 Genesis，右侧可在 Three.js 与 Filament 之间切换。勾选 **显示差异热力图**，检查该处是否明显变亮。首次采集时 Genesis 将玻璃呈现为白色实心球，另外两套渲染器能看到球后的竖线。[glTF 导入器](../src/genesis/resource/gltf_importer.cpp) 目前忽略透射扩展，后续 M1-2 和 M1-3 将分别处理材质渲染与资产导入。本项保留这个差距。
3. 点击 **下载场景 .gpkg** 可取得所选场景的独立包。下方两张表分别展示浏览器采样和可选的原生 Player 采样。原始数据见同目录的 `report.json`，其中保留输入文件、Web Player WASM 的 SHA-256 以及浏览器帧间隔。
4. 在 Editor 打开 **Pipeline → Regression → PBR Reference**，首次点击 **Record baseline**，已有基线时直接点 **Compare**。检查头盔、状态和差异图。画面完全相同时差异图全黑。这个入口用独立的原生 Player 测试内置头盔，不会启动浏览器或替换正在编辑的场景。

```sh
./build/bin/genesis_editor --assets assets --backend metal --workspace regression
# 也可直接打开基准场景，查看相机、灯光和模型实体
./build/bin/genesis_editor --assets assets --backend metal --workspace game --scene assets/scenes/pbr_reference.scene.json
```

## 生成报告

以下命令从仓库根目录执行。需要已配置的桌面构建、[Web Player 构建环境](P33_WEB.md)、支持 WebGPU 和 WebGL 2 的 Google Chrome，以及装有 NumPy、Pillow、Playwright 的 Python。本机使用 Python 3.14。修改渲染器后需重建相应的 Player。

```sh
cmake --build build --target GenesisEditor GenesisPlayer -j 6
bash scripts/build_web_player.sh
python3.14 -B tools/genesis_reference.py --fetch --native all
```

[采集脚本](../tools/genesis_reference.py) 首次用 `--fetch` 从 npm 下载 Three.js 0.188.0 与 Filament 1.53.4，核对 SHA-512 后缓存到 `build/reference/cache/`。只读取指定脚本和 WASM，不执行安装脚本。后续可省略 `--fetch` 离线复测。每次在输出目录下新建 `run-*`，最后一行打印报告路径。

- 缺省运行四个场景。只看材质可用 `python3.14 -B tools/genesis_reference.py --case gallery --case helmet`。
- 默认只测浏览器。加 `--native metal` 可同时录制 Metal 基线，也可选 `gl`、`vulkan`、`webgpu`。四种后端都可用时才选 `--native all`。
- 默认 `--warmup 30 --samples 90`。可用 `--out` 调整输出根目录，`--cache` 指定缓存目录。
- 离线单测运行 `ctest --test-dir build -R '^genesis_reference_tests$' --output-on-failure`。它检查输入、GLB、相机变换、打包和图像判定，实际渲染需运行采集脚本。

### 原生后端复测

以下例子使用上次 `--native all` 生成的材质展廊包。将第一行替换为实际输出目录。沿用录制时的设备、后端和帧数，切勿把新建的录制目录当作历史基线。

```sh
run_folder=build/reference/run-XXXXXXXX
python3.14 -B tools/genesis_regression.py compare "$run_folder/gallery/gallery.gpkg" \
  --out "$run_folder/gallery/native" --all-backends
./build/bin/genesis_editor --regression-dir "$run_folder/gallery/native"
```

复测更新 `native/latest.json`。离线 HTML 保留生成时的快照。原生 Player 按 [P6-1 的规则](P61_REGRESSION.md)比较同一后端的历史数据，四后端模式还会检查与同轮 GL 的画面差异。

## 对照条件

[标准场景](../assets/scenes/pbr_reference.scene.json) 提供相机、两盏方向光和环境光。三个渲染器读取同一份 GLB，使用相同的根变换，保持模型内部的节点变换。图像为 960 × 540，机位为 (0, 0, 4)，看向原点，垂直视场角 32°，裁剪范围 0.1 至 50。环境光强度 0.65，曝光 1。关闭阴影、动态分辨率、TAA、Bloom、SSAO 和非线性色调映射。

| 场景 | 输入 | 主要观察点 |
|---|---|---|
| helmet | `DamagedHelmet.glb` | 面罩发光、磨损边缘和金属管高光 |
| gallery | [脚本生成的 GLB](../tools/render_reference/gallery.py) | 从左到右为黄铜、玻璃透射与折射率、绒面、清漆。160 个火花固定为几何体 |
| car | `gtr.glb` | 车灯、轮毂、侧窗与车身高光连续性 |
| character | `1794802621_6397313850.glb` | 静态带甲角色的纹理、高光与内存开销 |

Genesis 和 Three.js 使用 `small_equirect.hdr`。Filament 使用从同一张 HDR 预过滤得到的 [KTX](../tools/render_reference/small_equirect_ibl.ktx)。只有更换环境或预过滤方法时才需要用 [Filament 1.53.4 的 cmgen](https://github.com/google/filament/releases/tag/v1.53.4) 重新烘焙。保留 `--no-mirror` 以对齐环境光方向，核对输出 `build/reference/fixed/fixed_ibl.ktx` 后替换工具目录中的 KTX，并更新 `fixture()` 校验的两个摘要。

```sh
cmgen -q -f ktx --size=128 --no-mirror --deploy=build/reference/fixed assets/textures/small_equirect.hdr
```

## 如何解读数据

- **位置与颜色分开看**。黑底上取 RGB 最大通道大于 9 的像素作为前景，前景占比须在 5% 到 95% 之间，并检查颜色变化。两张前景掩码的交并比低于 97% 时中止，先排查机位、模型或背景。掩码吻合仍可能有内部差异，例如展廊背景会遮盖轮廓统计中的玻璃变化。
- **画质**。平均绝对误差按两幅图前景的并集计算，每个 RGB 通道取值为 0 到 255。SSIM 衡量全图亮度结构。Genesis 使用 gamma 2.2，各引擎的输出色彩转换、光照单位、环境预过滤和材质模型存在差异。跨引擎的误差和 SSIM 用于定位差异，不应用同后端回归阈值判定优劣。
- **浏览器**。在同一 Chrome 中逐个打开隔离页面。Genesis 用 WebGPU，Three.js 与 Filament 用 WebGL 2。[采样脚本](../tools/render_reference/measure.js) 读取连续应用帧的浏览器动画回调间隔，受刷新率与调度影响。V8 的 JS 堆和后备存储是采样结束时的读数，无法代表进程总内存或 GPU 显存。站点体积含运行时及素材，gzip 按文件逐个压缩后求和，不能直接换算为 SDK 大小。
- **原生**。Player 使用离线固定步长。各后端 GPU 计时范围存在差异。桌面结果无法预测手机上的持续帧率、温升和功耗。固定火花和静态角色也无法衡量粒子模拟和动画开销。

## 首轮桌面实测

Apple M4 Max，macOS，Chrome 159.0.8154.113，默认采样参数。每列都以 Genesis 浏览器画面为比较起点。

| 场景 | 对 Three.js 前景平均误差 | 对 Filament 前景平均误差 | 对 Three.js 全图 SSIM | 对 Filament 全图 SSIM |
|---|---:|---:|---:|---:|
| 头盔 | 7.29 | 13.34 | 0.98440 | 0.95288 |
| 材质展廊 | 12.70 | 25.61 | 0.94660 | 0.89922 |
| 汽车 | 8.01 | 17.51 | 0.95281 | 0.92510 |
| 角色 | 11.89 | 17.29 | 0.97138 | 0.95118 |

12 份浏览器截图均通过非空与对齐检查，8 组对照中最低前景交并比为 99.95%。原生四场景各用四后端录制后再复测，16 组均通过，分别与自身基线的 SSIM 为 1。

下表为各站点的运行时和场景资源逐文件 gzip 压缩后的总大小，单位为 MiB。

| 场景 | Genesis | Three.js | Filament |
|---|---:|---:|---:|
| 头盔 | 6.97 | 3.69 | 5.23 |
| 材质展廊 | 3.85 | 0.65 | 2.19 |
| 汽车 | 6.36 | 3.08 | 4.62 |
| 角色 | 17.75 | 14.47 | 16.01 |

## 首轮评测结论

- **画质**。四组场景中，Genesis 与 Three.js 的前景平均误差均小于与 Filament 的误差，全图 SSIM 也均更高。这说明本次输入下 Genesis 的画面更接近 Three.js。两套参照都以头盔差异最小、材质展廊差异最大。展廊的前景交并比为 100%，玻璃球却完全遮住后方竖线。验收 M1-2 和 M1-3 时应同时检查透射、绒面边缘与清漆高光，单看轮廓会漏掉这些差异。
- **体积与内存**。四个 Web 站点中，Genesis 比 Three.js 多约 3.2 至 3.3 MiB，比 Filament 多约 1.7 MiB。差值随场景变化较小，值得在 M2 拆分统计运行时、默认资源和场景包的贡献。原生 Metal 的角色场景纹理缓存约 256 MiB，进程峰值 RSS 为 624 MiB，两者可能重叠，不能相加。可优先用该场景验证纹理压缩收益。
- **性能与稳定性**。三套渲染器在浏览器中的帧间隔中位数均约为 16.7 ms，受到刷新率限制，无法据此给 GPU 性能排名。16 组原生复测说明当前静态画面在本机可重复。评估移动端还需要在目标设备实测动态场景的持续帧耗时、温升与内存峰值。
