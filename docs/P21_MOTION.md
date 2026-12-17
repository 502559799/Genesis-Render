# P2-1 角色动画验收

在仓库根目录启动 [Motion Lab](../assets/scenes/p21_motion.scene.json)。

```sh
build/bin/genesis_editor --backend metal --workspace game --scene assets/scenes/p21_motion.scene.json
```

蓝色 Walk 持续播放行走动画，作为全频参照。橙色 Reach 的右臂跟踪红球。绿色 Runner 播放两倍速 Walk，在远处降低姿态采样频率。三个角色均来自同一份 `models/genesis_humanoid.glb`，每个实例有独立的姿态和输出。

## 观察方法

| 操作 | 预期 |
|---|---|
| 先看左上角，再切换 GPU skin | 支持计算的设备显示 GPU 3、CPU 0。切到 CPU only 后变成 GPU 0、CPU 3，派发归零，人物动作和阴影连续。设备没有计算能力时显示 CPU fallback。 |
| 关闭 IK，再打开 | 关闭时橙色角色恢复原片段动作，手不再跟球。重新打开后手追到红球，肘部朝指定方向弯曲。 |
| 点 Stop target | 红球停住，其他两个角色继续走动。此时可选中 Reach 编辑 Pole 和 IK weight。点 Move target 恢复，脚本会继续写入 Target。 |
| 把绿色角色 Bring closer，再 Move farther | Runner 从 1/4 变为 1/1，回到远处恢复 1/4。Held 是累计保留上次姿态的帧数，近处停止增长。距离读上一帧已完成的相机和世界变换，切换可延后一帧。 |
| 在远处关闭 LOD | Runner 恢复 1/1。默认三个角色都在动时，GPU 派发从每四帧 2、2、2、3 次的循环变为每帧 3 次。停球、暂停或姿态未变化时计数可能更低。 |

选中角色，展开 **MeshInstance3D → Skeleton / IK / LOD**。修改单项后可撤销、重做。对自有模型，先导入含 skin 和关节权重的 glTF/GLB，再在此开启所需选项。Tip node 是导入模型的节点索引，需有父节点和祖父节点。此示例节点 9 为手，8 为前臂，7 为上臂。其他模型请核对节点名。目标点和引导弯曲的 Pole 都使用模型空间坐标。移动世界空间目标时，先用角色世界变换的逆矩阵转换坐标。

## 数据和兼容性

场景和 Prefab 在实体的 `components` 内保存下列配置。省略 `skeleton` 时默认 CPU 蒙皮、逐帧采样、关闭 IK。运行时姿态、统计和 GPU 资源不写入文件。

```json
{
  "skeleton": {
    "gpu_skinning": true,
    "animation_lod": true,
    "lod_near": 12,
    "lod_far": 30,
    "ik": {
      "enabled": true,
      "tip": 9,
      "target": [0.82, 2, 0.24],
      "pole": [0.7, 0.4, 0.7],
      "weight": 1
    }
  }
}
```

[Lua 示例](../assets/scripts/p21_motion.lua) 通过 `world:find("Reach").Skeleton` 操作 `ik_enabled`、`ik_tip`、`ik_target`、`ik_pole`、`ik_weight` 和同名蒙皮、LOD 配置。可读 `ik_solved`、`lod_stride`、`sampled_frames`、`held_frames`。脚本在渲染前读取上次渲染统计。Editor RHI 报告的 `frame.animation` 提供 GPU/CPU 网格数、当帧蒙皮派发数、已求解 IK 和降频角色数。一个角色可含多个蒙皮网格。

## 实现与边界

- [GPU 蒙皮](../src/genesis/renderer/gpu_skinning.cpp) 在图形队列上执行计算着色器，每组 64 个线程。CPU 更新关节矩阵和法线矩阵，GPU 对每个顶点最多四个关节做线性混合。按姿态版本复用输出，主视角、阴影和其他视角共用结果。可见性标记和网格选择先于派发，各相机的视锥剔除发生在派发之后。保守包围盒来自各关节影响范围，无需每帧回读。CPU 光追几何按需补算顶点。
- [两骨 IK](../src/genesis/animation/skeleton.cpp) 在动画采样后修正一条链，保留原始局部姿态。目标过远或过近时钳制到可达距离。无效节点或零长度骨段跳过，布娃娃接管和恢复期间暂停 IK。求解成功表示完成约束计算，受长度或权重限制时末端仍可与目标有距离。
- [动画 LOD](../src/genesis/animation/animation_system.cpp) 依主相机到实体原点的距离分为每 1、2、4 帧采样一次。向近处返回时在阈值的 95% 切换，减少临界抖动。跳过采样仍推进时间、事件和片段切换。根运动、属性或方法轨道、动画树、交叉淡化和布娃娃保持全频。移动 IK 目标仍可独立更新姿态。
- 本机 Metal、Vulkan/MoltenVK、桌面 WebGPU 通过 GPU 回读验证。macOS OpenGL 4.1 缺少计算着色器，走 CPU。Web Player 通过 Emscripten 构建。本机没有 naga-cli，新增内嵌 WGSL 按 [GLSL 源码](../src/genesis/renderer/shaders/anim/skinning.comp) 等价编写并用 wgpu-native 创建模块和管线验证，尚未在浏览器实测。重新全量烘焙时应配齐 naga-cli、glslang、SPIRV-Cross 并启用 `--require-wgsl --require-msl`。
- 三个角色各 360 顶点。连续 16 帧开关远处角色 LOD，实测总派发从 48 次减少到 36 次。数字仅反映这组动画的计算提交量。小网格上 GPU 资源绑定和派发本身有成本，评估帧耗时需用实际角色规模和 Profiler。

## 复测

```sh
mkdir -p /tmp/p21_verify
for b in metal vulkan opengl webgpu; do
  GENESIS_VALIDATION=1 GENESIS_P21_CAPTURE_DIR=/tmp/p21_verify \
    build/bin/genesis_tests --backend "$b" --filter p21_motion || exit 1
done
build/bin/genesis_tests --backend webgpu --filter p21_wgsl
build/bin/genesis_tests --no-gpu
build/bin/genesis_editor_tests
build/bin/genesis_editor --backend metal --workspace game --frames 140 \
  --scene assets/scenes/p21_motion.scene.json --screenshot /tmp/p21_verify/editor.png \
  --rhi-report /tmp/p21_verify/editor.json --profile-report /tmp/p21_verify/profile.json
```

[自动用例](../tests/test_p21_motion.cpp) 注入鼠标点击五个控件，检查远中近采样、事件、迟滞、阴影、暂停复用、渲染路径切换和清场重载。额外构造非均匀缩放、多关节混合、越界关节和零权重。支持计算时回读顶点逐分量比对 CPU，误差上限 0.0002。相同冻结姿态的画面平均绝对差须小于 0.001。
