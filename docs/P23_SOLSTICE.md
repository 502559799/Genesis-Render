# P2-3 Solstice 光照和体积云雾验收

在仓库根目录启动 [Solstice 场景](../assets/scenes/p23_solstice.scene.json)。Game 工作区使用场景的主相机。3D 自由编辑视口有独立的绘制命令，验收以 Game 和 Pipeline 的主场景输出为准。

```sh
build/bin/genesis_editor --backend metal --workspace game --scene assets/scenes/p23_solstice.scene.json
```

## 用六个按钮观察效果

| 操作 | 观察位置和预期 |
|---|---|
| 点 **DDGI ON** 关闭，再打开 | 橙色板本身一直发光。观察旁边的柱子背面、石台和地面阴影，关闭后橙色反弹光消退，重新开启后分批恢复。 |
| 保持 DDGI 开启，点 **Move panel** | 橙色板从左侧移动到右侧，橙色反弹光也随之转移。场景没有跟随板移动的点光源。关闭 DDGI 再移动，仍会看到几何体与直射阴影变化。 |
| 点 **Fog ON** 关闭，再打开 | 对比远处的岩柱和近处的台阶，远处轮廓受雾影响更明显。 |
| 点 **Sky view** | 主相机向上转到 32°，石柱顶部挡住后面的云。点 **Court view** 回到庭院。仅改变视角不会重新计算世界空间探针。 |
| 点 **Pause wind** | 云和雾的噪声位移停在当前相位。切换 **Clouds** 做同机位对照，再点 **Resume wind** 恢复。 |
| 点 **Clouds ON** 关闭，再打开 | 蓝灰色天空保留，云层和云内的明暗变化消失。三种效果全关后，主场景不再执行这个额外的 HDR pass。 |

左上角显示已填充的探针数、前一帧实际更新数和主射线数。示例总数 108，每次最多更新 18 个，每个探针发出 64 条主射线。启动或移动发光板时需要 6 次更新。静止后显示 `108 of 108 probes / 0 updated / 0 primary rays`，此时 GPU 继续采样缓存结果。要看清分批更新，可将预算降到 1。

## 接入自己的场景

在 Editor 的 **Pipeline → DDGI / Volumetric clouds & fog** 展开参数。调整 Probe center 和 Probe spacing 让网格覆盖主要受光区域。把一块不透明材质的 emissive 和 emissive_strength 调高，在附近放一面浅色墙，观察反弹光。环境有主方向光时可看到云内的明暗差异。在 Pass 预览里查看 **Atmosphere + DDGI**。三种效果合用一个 HDR 输出，预览显示合成结果。

场景顶层的 `render` 和 Lua 的 `renderer.settings` 使用相同字段，参见 [控制脚本](../assets/scripts/p23_solstice.lua)。旧场景未配置时三项默认关闭。下列片段是示例配置。

```json
{
  "render": {
    "ddgi": true,
    "ddgi_strength": 1.2,
    "probe_center": [0, 3.32, 1],
    "probe_spacing": 3,
    "probe_budget": 18,
    "volume_fog": true,
    "fog_density": 0.025,
    "fog_height": 0,
    "volume_clouds": true,
    "cloud_base": 7.3,
    "cloud_cover": 0.45,
    "cloud_speed": 0.042,
    "volume_steps": 28
  }
}
```

| 参数 | 范围与影响 |
|---|---|
| ddgi_strength | 0–5，缩放接收面的反弹光 |
| probe_center、probe_spacing | 世界空间中心及相邻探针间距，间距 0.5–12。扩大间距覆盖更多区域，也会丢失局部细节 |
| probe_budget | 每次更新 1–36 个探针。动态场景调小可减少单帧射线量，同时延长光照响应时间 |
| fog_density、fog_height | 消光系数 0–0.25，高度基准 -100–100。越高雾越稀薄 |
| cloud_base、cloud_cover | 云底高度 -100–500，覆盖参数 0–1。云层厚度固定为 7 个世界单位 |
| cloud_speed | -1–1，噪声空间位移速度。负值反向移动，0 暂停 |
| volume_steps | 云层内采样 6–40 步，前后雾区各最多取一半步数且至少 4 步。高分辨率设备可先降低此值 |

## 技术边界

- [CPU 探针更新](../src/genesis/renderer/irradiance.cpp) 使用引擎已有 BLAS/TLAS，按网格复用加速结构，刚体变换变化时更新实例。方向光、点光、聚光和自发光材质贡献一次漫反射，命中点向光源发射遮挡射线。每个探针存储六方向辐照度和距离的一、二阶矩。固定 6 × 3 × 6 网格，超出后逐渐淡出。持续移动时有分批更新延迟，薄墙附近仍可能漏光。
- 采集主场景视锥剔除前的静态三角网格、刚性变换和已加载地表。使用材质颜色及发光系数，地表用近似反照率。纹理逐点采样、透明度裁剪、骨骼变形、单株植被和自定义绘制命令未参与探针追踪。首次构建网格加速结构和命中后的阴影射线开销不受探针数量预算完全约束。
- [GPU 合成](../src/genesis/renderer/shaders/post/atmosphere.frag) 在 TAA 和色调映射之前，从场景深度重建位置及几何法线，对邻近八个探针按距离、朝向与遮挡插值。Forward 缺少独立的反照率缓冲，接收面颜色从线性场景颜色近似得到。透明物体依赖其背后的深度。云使用分层三维噪声、向光采样和消光积分，雾按高度和距离积分。最远积分距离 150，低步数和掠射角下可能出现采样颗粒。云影只在云层内部估计。
- 主相机的 Forward、内置 FrameGraph 和可视化管线首个 Scene 节点接入该 pass。独立 Hybrid 源、其他 Scene 分支及完全自定义 CommandBuffer 保持原有语义。GPU Ray Queue 仍在 P2-5。
- 用 `--rhi-report` 检查 `frame.atmosphere` 的 active、probes、updates、rays、shadow_rays、hits、instances、skipped、blas_builds 和 probe_cpu_ms。CPU 时间覆盖加速结构更新和探针计算，不含场景收集或 GPU 合成。Lua 可读取 `renderer.probe_count`、`probe_updates`、`probe_rays` 和 `atmosphere_active`。

## 实测与回归

Apple M4 Max、Metal、Release，Game 输出 928 × 606。以同一份示例场景仅切换三个布尔字段，每组启动 Editor 165 帧，丢弃前 35 帧，统计其余 130 帧的整帧 GPU 时间。使用 `--profile-report` 的 `frames[].gpu_ms`。各 pass 的光栅阶段时间可能重叠，不做加和。

| 启用项 | 中位数 | P95 |
|---|---:|---:|
| 全关 | 1.23 ms | 2.39 ms |
| DDGI | 1.89 ms | 3.04 ms |
| DDGI + 雾 | 3.37 ms | 4.03 ms |
| DDGI + 雾 + 云 | 4.61 ms | 7.04 ms |

以上为本机一次固定机位测量，包含 Editor 绘制。仰视时云层占屏比例更高，结果会变化。静态场景的探针缓存命中情况不能代表持续移动光源的 CPU 开销。

```sh
build/bin/genesis_tests --no-gpu
build/bin/genesis_editor_tests
for backend in metal vulkan opengl webgpu; do
  GENESIS_VALIDATION=1 GENESIS_P23_CAPTURE_DIR=/tmp/solstice-captures build/bin/genesis_tests --backend "$backend" --filter p23_solstice || exit 1
done
build/bin/genesis_editor --backend metal --headless --scene assets/scenes/p23_solstice.scene.json --export-package /tmp/Solstice.gpkg
build/bin/genesis_player --backend metal --package /tmp/Solstice.gpkg
python3 tools/genesis_cli.py export-web /tmp/Solstice.gpkg -o /tmp/solstice-web --runtime-dir build-web/bin
python3 -m http.server 8080 --bind 127.0.0.1 --directory /tmp/solstice-web
```

[专项测试](../tests/test_p23_solstice.cpp) 包括遮挡、光照变化、静态复用、场景清空、六个按钮、排除 HUD 的像素差异、预览、分辨率切换及场景重载。浏览器需用最新编译的 Web Player 打开 `http://127.0.0.1:8080/` 并复核控制台、画面和交互。本机已用 Chrome 验证。
