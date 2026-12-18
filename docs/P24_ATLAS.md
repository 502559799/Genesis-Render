# P2-4 虚拟纹理与资源流送

## 验收 Atlas

在仓库根目录启动 Editor，进入 Game 工作区。也可以加载从该场景导出的 Atlas.gpkg。

```sh
build/bin/genesis_editor --backend metal --workspace game --scene assets/scenes/p24_atlas.scene.json
```

地图是带 Unlit 材质的 3D 平面。Lua 只负责相机、按钮和 HUD，删去脚本后材质仍会随视角流送。地图使用 4032 × 4032 的 sRGB 数据，最高精度为每边 32 页。按以下顺序操作，能在相同镜头下比较模糊与清晰两种状态。

1. 等待 Overview 显示 Ready。在 960 × 540 下，目标 mip 为 2，48 个可见页加常驻根页，共 49/64。稳定时 pending 与每帧上传量均归零。
2. 点击地图内的 **Pause**，再点 **Next stop**。在首次进入 Pine Hill 时，应看到模糊但完整的站名。目标 mip 已变为 0，24 个页仍待加载。暂停只把新细页预算设为 0，相机和页表仍能更新。
3. 点 **Resume**。相机保持不动，站名和街道变清晰。默认最多每帧上传 2 个细页。切换 **Grid** 会显示当前实际采样的页边界，关闭后不应看到边线或裂缝。
4. 用 **Next stop / Previous** 切换区域。缓存达到 64 后，evicted 继续增长，resident 保持 64。**Full map** 恢复总览。反复访问同一区域时可能直接命中缓存，可换到未访问的站点。
5. 点 **pages / f** 在 1、2、4、8 页之间切换。Pipeline 的 **Virtual textures / Streaming** 支持 0 至 8 页和边界显示。预算是上限，桌面实际吞吐取决于异步读取进度。

目标 mip 数字越小，分辨率越高。HUD 来自上一个渲染帧。RHI 报告的 `frame.virtual_textures` 汇总可见图集，mip 是其中最粗的目标层。wanted 统计目标页，pending 排除读坏的页，failed 统计该资源生命周期内的坏页。上传字节包含发生变化的页表，不含初始化、驱动对齐或文件读量。

## 制作与使用

安装 Pillow 后，用离线工具将一张 sRGB 底色图制作为独立文件。工具会将图像重采样为正方形，建议使用方形输入。每边页数可选 2、4、8、16、32 或 64，对应 252 至 8064 像素。小贴图建议继续使用普通图片。

```sh
python3 tools/pack_virtual_texture.py source.png assets/textures/world.gvt --grid 32
```

在 Inspector 的 Albedo / BaseColor 中选择该文件，或在 scene.json 中绑定。资源库保留 GVT 原始文件，包导出器随材质打包。旧场景缺省每帧 4 页，关闭页边界，普通图片继续使用现有材质路径。

```json
{
  "render": {"vt_budget": 2, "vt_borders": false},
  "materials": [
    {"name": "Map", "shading": "unlit", "textures": {"base_color": "textures/world.gvt"}}
  ]
}
```

## 实现和边界

- GVT1 文件头为四字节魔数、每边页数和总页数，后两项为小端 uint32。每页索引由 uint32 压缩长度和原始像素 CRC32 构成，层级从粗到细、层内按行存储。每页单独 zlib 压缩，126 × 126 有效像素，四边各 1 像素取相邻页，外沿重复。校验索引和文件长度后只同步解压根页。坏细页保留祖先显示，重新载入资源后可重试。
- 纹理缓存按路径复用。每个 GVT 固定分配 1024 × 1088 RGBA8 图集，共 4.25 MiB，含 64 个物理页和表区。示例完整最高层展开约 62 MiB，未计 mip。页淘汰只复用图集槽位，Resources 中整张图集的字节数保持不变。多个不同文件分别分配图集，整体沿用原有纹理预算回收机制。
- CPU 从主相机或独立编辑视口收集可见网格。静态网格按裁剪后的屏幕范围和 UV0 包围矩形选级，合并同图多实例需求，工作集过大时整体降低精度。每个图集使用一个目标层。蒙皮、动态顶点、无 CPU 几何或超过 2048 三角形的单个网格采用保守全图估计。适合大平面、地图、分块表面。其他离屏相机可采样已驻留页，不另做反馈。
- 桌面共享一个后台读取线程，每次只保留一批请求。只接受仍匹配资源实例和可见需求的结果。Web 先加载完整 gpkg，在 MEMFS 内按页读取并在主线程限额解压，未实现 HTTP Range。页和页表一起经命令缓冲区拷贝，暂存区按在途帧延迟释放。每个细页为 64 KiB，每个更新的表为 16 KiB。
- 片元着色器先查页表，再用页内坐标双线性采样图集。未命中时逐级采用可用祖先，根页始终驻留。普通网格与实例化网格使用对应着色器，虚拟材质退出 Meshlet 路径。当前只支持 BaseColor，不含法线、其他通道、GPU 反馈、各向异性或跨层混合。RHI 的 `paged_atlas` 表示可移植实现，稀疏驻留的设备探测单独保留。

## 自动验证

```sh
cmake --build build --target GenesisTests GenesisEditor GenesisEditorTests -j 8
for backend in metal vulkan opengl webgpu; do
    GENESIS_VALIDATION=1 GENESIS_P24_CAPTURE_DIR=/tmp/p24 \
        build/bin/genesis_tests --backend "$backend" --filter p24_atlas || exit 1
done
```

测试检查独立页解码、边缘像素、截断和损坏、实际点击、排除 HUD 后的像素差、上传上限与稳定状态、淘汰后返回原图、材质复制与禁用、热重载、旧场景默认值和小物体选级。
