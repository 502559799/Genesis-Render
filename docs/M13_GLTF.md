# M1-3 glTF 导入与形变动画

[Iris 场景](../assets/scenes/gltf_import_lab.scene.json) 用三个独立的 MeshInstance3D 播放同一份模型的三种编码。看上去越一致，说明压缩前后的几何、动画和材质还原得越好。三份 GLB 都有 2,407 个顶点、4,464 个三角形、相同的五张内嵌 PNG、两个形变目标和三段动画。场景中的 [Lua](../assets/scripts/gltf_import_lab.lua) 只负责同步切换动画。

## 在 Editor 中验收

在仓库根目录运行。示例使用 macOS Metal，其他平台可选本机可用的 `gl`、`vulkan` 或 `webgpu`。

```sh
cmake --build build --target GenesisEditor GenesisPlayer GenesisTests -j 6
./build/bin/genesis_editor --assets assets --backend metal --workspace game --scene assets/scenes/gltf_import_lab.scene.json
```

1. 查看 **Game** 视口。背板的一、二、三根金色短线从左到右对应原始 GLB、Draco、Meshopt。三件青瓷应同步变化，金色条纹始终贴着表面。侧边模型受透视、视角和反射影响，高光位置允许不同。
2. 选中场景树的 **02 / Draco**。右侧 **MeshInstance3D → Morph Targets** 显示当前形变权重，只读。这里的模型没有骨骼，所以不会显示 Skeleton / IK / LOD。每轮 6 秒，起始两个权重为 0，约 2 秒时 Twist 为 1，轮廓扭转。约 4 秒时 Petals 为 1，轮廓呈花瓣状。6 秒恢复初始形状。
3. 在 **AnimationPlayer** 点 **Pause**，只有中间模型与权重停止变化。点 **Resume** 继续。在 **Clip** 切换片段只影响当前选中的实体。要重新对齐三件模型，让运行中的视口获得键盘焦点，按主键盘的数字键。每次按下都会从头播放。
4. 如需试调材质，可在此单材质模型点 **Override all slots**，展开 **Advanced PBR** 调整 Clearcoat、Anisotropy、Sheen，再查看 **Material Texture Maps → Physical Maps**。完成后撤销或重新加载原场景。多材质模型执行覆盖会把第一个子网格的材质副本应用到全部子网格，查看动画时可保持 **Using original model materials**。

| 按键 | Clip | 观察重点 | 0.5 秒时 Twist |
|---|---|---|---:|
| 1 | Bloom | 三次样条，接近关键帧时减速 | 0.15625 |
| 2 | Linear | 两个关键帧之间等速变化 | 0.25 |
| 3 | Steps | 保持当前姿态，约每两秒跳到下一姿态 | 0 |

导入自己的资源时，将 GLB 或带有配套 BIN、贴图的 glTF 放进资产目录，从 FileSystem 拖到 **Model Asset**。动画片段由模型加载，使用已有的 AnimationPlayer 和 AnimationTree 控制。纯静态形变使用文件给定的初值，无需脚本驱动。模型中的形变目标可用于表情、口型或物体变形，必须和基础网格保持相同的顶点顺序与数量。

## 运行时如何处理

- [导入器](../src/genesis/resource/gltf_importer.cpp) 继续使用 cgltf，支持 GLB 内嵌图、外部图、Base64 图片和稀疏访问器。[解码层](../src/genesis/resource/gltf_compression.cpp) 读取 `KHR_draco_mesh_compression` 三角网格和 `EXT_meshopt_compression`、`KHR_meshopt_compression` 缓冲视图。Draco 使用独立属性 ID。Meshopt 支持顶点、三角索引与索引序列，以及 OCTAHEDRAL、QUATERNION、EXPONENTIAL、COLOR 后过滤。引擎静态编入 [Draco 1.5.7 的 glTF 解码子集](../src/external/draco/GENESIS.md) 和 [meshoptimizer 1.0](../src/external/meshoptimizer/LICENSE.md) 的三个编解码源文件，运行时无额外下载。这里只导入已有编码，导出场景不会自动重压缩模型。
- [动画轨道](../src/genesis/animation/animation.hpp) 复用 Value 轨道 `weights[n]`。节点权重优先于网格默认值，均缺省时为 0。各实例独立计算位置、法线和切线增量，先形变再蒙皮。使用 [原有姿态系统](../src/genesis/animation/skeleton.cpp) 更新顶点流及包围盒。含形变的网格由 CPU 计算并动态上传，姿态不变时复用结果。普通骨骼网格仍能走原 GPU 蒙皮路径。静态 MeshLibrary 导入烘焙默认姿态。
- 在 [M1-2 高级 PBR](M12_MATERIALS.md) 上扩展 Lit 材质。支持清漆、透射、折射率、体积厚度与 Beer–Lambert 衰减、各向异性、绒面、`KHR_materials_unlit` 和 `KHR_materials_emissive_strength`。厚度按世界单位近似，折射仍采样屏幕颜色，绒面环境光使用近似项。尚未覆盖所有 glTF 扩展，例如逐贴图 `KHR_texture_transform`、虹彩和色散。KTX2 / Basis Universal 另列在 M2-1。

### 贴图与成本

原有五个基础贴图槽保持可用。扩展贴图按下表合并，来源可各自选择 UV0 或 UV1。尺寸不同的通道在导入时按各轴最大尺寸做最近邻重采样，超过 4096² 像素时按比例限制。缺少的乘数通道填 1。已合并的绒面图可直接复用，完成合图后释放没有其他引用的源图。本例每个模型常驻内嵌图从七张降至五张，减少两张 128 × 64 RGBA8 的 CPU 像素数据，共 64 KiB。

| Physical Maps | 通道 | 采样方式 |
|---|---|---|
| Surface RGBA | R 清漆强度，G 清漆粗糙度，B 透射，A 体积厚度 | 线性 |
| Coat Normal | RGB 清漆层切线空间法线，独立缩放 XY | 线性 |
| Anisotropy | RG 拉丝方向，B 强度 | 线性 |
| Sheen RGBA | RGB 绒面颜色，A 粗糙度 | RGB 按 sRGB 解码，A 线性 |

普通材质的 UBO 为 128 字节。启用扩展贴图、Lit 绒面或体积衰减时使用 176 字节的变体，片元阶段含场景资源共声明 15 个纹理采样槽。该变体走常规绘制，GPU Driven 和 Meshlet 路径会回退。对大量形变角色或高分辨率材质，需另外测量 CPU 形变、上传和采样开销。

## 同机位复测

在已构建桌面 Player 的机器上运行，Python 依赖见 [P6-1](P61_REGRESSION.md)。[对照工具](../tools/compare_gltf_import.py) 只保留一个居中模型、固定相机、灯光和背景，调用同一个 Player，以 1/60 秒步长分别在第 121 和 241 帧截图。输出目录中有原图、差异热力图和 report.json。四后端命令适用于同时构建并可运行四个后端的机器。重复测量已有基线时把 record 换成 compare。

```sh
./build/bin/genesis_tests --all-backends --filter m13
python3 tools/compare_gltf_import.py --backend metal --out build/gltf-comparison
python3 tools/genesis_regression.py record assets/scenes/gltf_import_lab.scene.json --all-backends --out build/gltf-regression --warmup 30 --samples 90
```

Apple M4 Max，Metal，960 × 540。下表比较整个 GLB 的字节数和相对原始模型的全图 SSIM。位置误差从原形、混合形态和扭转形态采样，按 UV 网格还原顶点对应关系，单位为模型局部单位。

| 模型 | GLB 字节 | 缩小 | 最大位置误差 | Twist SSIM | Petals SSIM |
|---|---:|---:|---:|---:|---:|
| [原始](../assets/models/iris_raw.glb) | 251,556 | — | 0 | 1 | 1 |
| [Draco](../assets/models/iris_draco.glb) | 165,344 | 34.27% | 0.00003368 | 0.999928 | 0.999936 |
| [Meshopt](../assets/models/iris_meshopt.glb) | 175,664 | 30.17% | 0 | 1 | 1 |

本例 Draco 的量化影响了少量像素，两张截图中 RGB 任一通道相差超过 8 的像素占比分别为 0.00116% 和 0.00039%。Meshopt 两张截图的 RGB 逐像素相同。不同导出器和量化设置会改变结果。GLB 变小只能说明本例的存储和传输量减少。解码后仍需完整顶点与纹理，且包含模型的 .gpkg 还会另做压缩。

[自动测试](../tests/test_m13_gltf.cpp) 覆盖几何拓扑、位置、稀疏目标、权重优先级、实例隔离、形变与蒙皮次序、插值、非法缓冲范围、姿态暂停和跳转、四个扩展贴图槽、透射、FrameGraph 以及 Lua 通过 2、3、1、1 同步切换和重播。本轮四后端 360 项检查通过。另复测 M1-2、animation3d、P1-3、P1-5、P1-6 和六组 CTest。

### 三模型场景与跨引擎对照

同机用 Iris 包预热 30 帧，采集 90 帧。四个原生后端均非黑屏，每帧 10 次绘制。Vulkan、Metal、原生 WebGPU 与 OpenGL 的画面 SSIM 均为 0.999720。Metal GPU 耗时中位数约 0.183 ms，P95 约 0.226 ms。计时针对完整示例帧，未测解码耗时。Chrome WebGPU 另测帧间隔中位数 16.7 ms，受显示刷新率限制。此处均为桌面结果，移动设备的持续性能、内存和功耗还需真机测量。

用 [M1-1 基准工具](M11_REFERENCE.md) 复测同一组输入。头盔、汽车、角色的 Genesis 浏览器截图与 M1-2 逐字节相同。展廊第三颗红球新增绒面反射。前景平均绝对误差越低、全图 SSIM 越高，画面越接近对应参考。

| 展廊参考 | 前景 MAE，M1-2 → M1-3 | 全图 SSIM，M1-2 → M1-3 |
|---|---:|---:|
| Three.js 0.188.0 | 4.2014 → 3.2480 | 0.976916 → 0.983903 |
| Filament 1.53.4 | 17.0926 → 17.8863 | 0.930307 → 0.928880 |

本次展廊更接近 Three.js，与 Filament 的差异略增。两套参考的材质模型、环境预过滤及色彩转换存在差异，无法用单一参考评判物理准确性。展廊 Web 站点按文件 gzip 后从 4,216,641 增至 4,368,772 字节，增加约 149 KiB，包含本轮解码器、渲染和着色器改动。
