# M1-2 高级 PBR 材质

[Surface Lab](../assets/scenes/pbr_surface_lab.scene.json) 提供四组可编辑的对照物。场景用引擎原生网格、相机、灯光和材质搭建。材质可用于其他场景，可在 Editor、Lua 反射和场景 JSON 中调节。

## 打开和验收

在仓库根目录运行。macOS 示例使用 Metal，也可替换为本机可用的 `gl`、`vulkan` 或 `webgpu`。

```sh
cmake --build build --target GenesisEditor GenesisPlayer -j 6
./build/bin/genesis_editor --assets assets --backend metal --workspace game --scene assets/scenes/pbr_surface_lab.scene.json
```

在左侧场景树选择下排球体，在右侧 **MeshInstance3D** 的材质区域展开 **Advanced PBR**。悬停可查看各滑杆说明。若材质由多个实体共用，可先点 **Make Unique**。使用左上角撤销按钮还原修改。

| 从左到右 | 上排与下排的区别 | 手动验证 |
|---|---|---|
| 01 红色涂层 | Satin 为粗糙基材，Lacquer 在相同基材上增加一层清漆 | 选择 `01 / Lacquer`。将 Clearcoat 从 1 拉到 0，锐利的白色高光应消退。恢复后调高 Coat Roughness，观察高光变宽 |
| 02 薄玻璃 | 上排 Opaque 挡住三条竖线，下排 Thin glass 透出竖线并保留高光 | 选择 `02 / Thin glass`。保持 Blend Mode 为 Opaque，调低 Transmission。背景逐渐被基材遮住，玻璃本身的反射仍可见 |
| 03 折射率 | 两颗球的厚度均为 0.47，上排 IOR 为 1.08，下排为 1.64 | 选择 `03 / Crystal`。把 IOR 拉到 1.08，观察球后竖线偏移量。将 Glass Thickness 拉到 0，背景应恢复为直线 |
| 04 拉丝金属 | 同一金属和粗糙度，上排高光横向伸展，下排旋转 90° | 选择 `04 / Vertical`。把 Brush Angle 从 90° 调到 0°，再把 Anisotropy 调到 0，观察高光变回各向同性 |

## 参数与兼容性

材质沿用场景顶层的 `materials` 数组和实体的 `material` 引用。以下名称也用于反射属性。所有新增字段均可省略。已有材质默认不启用新增效果。

| 属性 | 缺省值 | 含义 |
|---|---:|---|
| `clearcoat` | 0 | 清漆覆盖强度，0 到 1 |
| `clearcoat_roughness` | 0 | 清漆层的感知粗糙度，0 到 1，独立于基材粗糙度 |
| `transmission` | 0 | 非金属部分的透射比例，0 到 1。完全金属和 Additive 不启用透射 |
| `ior` | 1.5 | 介质相对空气的折射率，渲染范围 1 到 3。水约为 1.33，玻璃约为 1.5 |
| `transmission_thickness` | 0 | 以世界单位近似光线在介质内行进的距离。0 表示薄片。与次表面散射的 `thickness` 分开 |
| `anisotropy` | 0 | 切线方向高光的伸展强度，0 到 1 |
| `anisotropy_rotation` | 0 | 相对网格切线的旋转角。JSON 和脚本用弧度，检查器显示角度 |

```json
{
  "name": "Frosted glass",
  "base_color": [0.84, 0.97, 1.0, 1.0],
  "metallic": 0.0,
  "roughness": 0.28,
  "transmission": 0.95,
  "transmission_thickness": 0.12,
  "ior": 1.5
}
```

- 使用 Renderer Default、Cook-Torrance 或 Blinn-Phong 可见新增参数。各向异性高光使用 GGX。Cloth、Subsurface 和 Unlit 保持原有着色模型。材质 UBO 复用互斥模型的两个向量，仍为 128 字节。
- M1-2 的 [glTF 导入器](../src/genesis/resource/gltf_importer.cpp) 读取 `KHR_materials_clearcoat`、`KHR_materials_transmission`、`KHR_materials_ior`、`KHR_materials_anisotropy` 的标量和 `KHR_materials_volume` 的厚度系数。厚度按世界单位近似。后续 [M1-3](M13_GLTF.md) 增加扩展贴图、体积吸收、独立清漆法线和 glTF 绒面，保留原有五个贴图槽位。
- [着色器](../src/genesis/renderer/shaders/common/advanced_pbr.h) 按折射率计算介质的正入射反射率，清漆反射按菲涅耳权重衰减下层光照。各向异性按旋转后的切线计算双轴 GGX 分布与 Smith 可见性，环境反射使用弯曲法线近似。需要可靠的网格切线才能精确控制拉丝方向。

## 成本与边界

- [绘制路径](../src/genesis/renderer/render_system_frame.cpp) 将可透射网格放进按距离排序的透明列表。首次绘制玻璃时复制当时的场景颜色，同一列表内的玻璃共享这一份快照。没有可见玻璃时无需复制。清漆和拉丝材质可继续使用不透明实例化与 Meshlet 路径。
- 快照在色调映射前获取。960 × 540 的 RGBA16F 快照约 3.96 MiB，1920 × 1080 约 15.82 MiB。缓存与已有的临时拷贝目标共用，连续四帧未使用会退出缓存，GPU 资源延迟销毁。自定义命令单独绘制玻璃时可能需要额外快照。
- 折射使用屏幕空间近似，按法线和折射率计算折射方向，再投影厚度产生的偏移。粗糙玻璃最多采样五次。视野外物体、多层玻璃间的递归折射、焦散和有色透光阴影未覆盖。直接绘制到不可采样的交换链时退回预乘混合，保留表面反射和薄片透光，不产生背景偏移。独立光追管线不受本项修改。
- 以下首轮结果来自 M4 Max 桌面和 Chrome，移动端的显存带宽、温升与持续帧率还需另测。

## 与 M1-1 的实测对照

相同 GLB、相机、灯光、HDR 和 960 × 540 采样配置。原始展廊包无需修改。左起第二颗球已能透出竖线，第四颗球呈现清漆高光。第三颗球在 M1-2 测量时使用基础材质，M1-3 起显示绒面。

| 材质展廊指标 | M1-1 | M1-2 |
|---|---:|---:|
| 对 Three.js 前景 RGB 平均绝对误差，0 到 255 | 12.70 | 4.20 |
| 对 Three.js 全图 SSIM | 0.94660 | 0.97692 |
| 对 Filament 前景 RGB 平均绝对误差，0 到 255 | 25.61 | 17.09 |
| 对 Filament 全图 SSIM | 0.89922 | 0.93031 |
| 原生 Player 每帧绘制次数 | 8 | 9 |
| 原生 Metal GPU 耗时中位数 | 0.107 ms | 0.153 ms |

这些数字描述本次固定画面。不同材质模型和颜色转换仍会造成差异。新增着色器等使本次 Web 站点 gzip 体积增加约 172 KiB。头盔、汽车、角色的浏览器画面与 M1-1 逐像素相同，这三个包在四个桌面后端与各自历史基线复测也均通过。

## 复测

```sh
cmake --build build --target GenesisTests GenesisEditorTests -j 6
./build/bin/genesis_tests --all-backends --filter m12
./build/bin/genesis_editor_tests
bash scripts/build_web_player.sh
python3.14 -B tools/genesis_reference.py --case gallery --native all
```

浏览器依赖与首次缓存见 [M1-1 基准说明](M11_REFERENCE.md)。[材质测试](../tests/test_m12_materials.cpp) 检查 glTF 系数、克隆与旧模型、基材透射图案、各项参数变化、多个玻璃物体共享一次拷贝、停用后恢复以及 FrameGraph。Editor 测试覆盖材质快照和场景保存再加载。
