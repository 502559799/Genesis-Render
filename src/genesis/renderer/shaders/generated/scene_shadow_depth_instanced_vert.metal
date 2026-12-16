#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

struct GpuVisibleIndices
{
    uint indices[1];
};

struct PushConstants
{
    float4x4 u_shadow_vp;
    uint4 u_batch_params;
};

struct GpuInstance
{
    float4x4 model;
    float4x4 normal_matrix;
    float4 bounds_sphere;
    uint4 meta;
};

struct GpuInstances
{
    GpuInstance instances[1];
};

struct main0_out
{
    float4 gl_Position [[position]];
};

struct main0_in
{
    float3 a_position [[attribute(0)]];
};

vertex main0_out main0(main0_in in [[stage_in]], const device GpuInstances& gpu_instances [[buffer(0)]], const device GpuVisibleIndices& gpu_visible [[buffer(1)]], constant PushConstants& _21 [[buffer(24)]], uint gl_InstanceIndex [[instance_id]])
{
    main0_out out = {};
    uint inst_id = gpu_visible.indices[_21.u_batch_params.x + uint(int(gl_InstanceIndex))];
    float4x4 inst_model = gpu_instances.instances[inst_id].model;
    out.gl_Position = (_21.u_shadow_vp * inst_model) * float4(in.a_position, 1.0);
    out.gl_Position.y = -(out.gl_Position.y);    // Invert Y-axis for Metal
    return out;
}

