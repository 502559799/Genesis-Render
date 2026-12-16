#pragma clang diagnostic ignored "-Wunused-variable"

#include <metal_stdlib>
#include <simd/simd.h>
#include <metal_atomic>

using namespace metal;

struct GpuCullParams
{
    float4 u_planes[6];
    uint4 u_counts;
    uint4 u_offsets;
    float4 u_camera_max_dist;
};

struct GpuInstance
{
    float4x4 model;
    float4x4 normal_matrix;
    float4 bounds_sphere;
    uint4 meta;
};

struct GpuInstance_1
{
    float4x4 model;
    float4x4 normal_matrix;
    float4 bounds_sphere;
    uint4 meta;
};

struct GpuInstances
{
    GpuInstance_1 instances[1];
};

struct GpuBatches
{
    uint4 batches[1];
};

struct GpuIndirectCommands
{
    uint words[1];
};

struct GpuVisibleIndices
{
    uint indices[1];
};

constant uint3 gl_WorkGroupSize [[maybe_unused]] = uint3(64u, 1u, 1u);

kernel void main0(constant GpuCullParams& _24 [[buffer(0)]], const device GpuInstances& gpu_instances [[buffer(1)]], const device GpuBatches& gpu_batches [[buffer(2)]], device GpuIndirectCommands& gpu_indirect [[buffer(3)]], device GpuVisibleIndices& gpu_visible [[buffer(4)]], uint3 gl_GlobalInvocationID [[thread_position_in_grid]])
{
    uint idx = gl_GlobalInvocationID.x;
    if (idx >= _24.u_counts.x)
    {
        return;
    }
    GpuInstance inst;
    inst.model = gpu_instances.instances[idx].model;
    inst.normal_matrix = gpu_instances.instances[idx].normal_matrix;
    inst.bounds_sphere = gpu_instances.instances[idx].bounds_sphere;
    inst.meta = gpu_instances.instances[idx].meta;
    uint batch_id = inst.meta.x;
    if (batch_id >= _24.u_counts.y)
    {
        return;
    }
    bool visible = true;
    bool _79 = _24.u_counts.z != 0u;
    bool _88;
    if (_79)
    {
        _88 = inst.bounds_sphere.w > 0.0;
    }
    else
    {
        _88 = _79;
    }
    if (_88)
    {
        float3 c = inst.bounds_sphere.xyz;
        float r = inst.bounds_sphere.w;
        for (int i = 0; i < 6; i++)
        {
            if ((dot(_24.u_planes[i].xyz, c) + _24.u_planes[i].w) < (-r))
            {
                visible = false;
                break;
            }
        }
        bool _137;
        if (visible)
        {
            _137 = _24.u_camera_max_dist.w > 0.0;
        }
        else
        {
            _137 = visible;
        }
        if (_137)
        {
            float3 d = c - _24.u_camera_max_dist.xyz;
            float max_d = _24.u_camera_max_dist.w + r;
            if (dot(d, d) > (max_d * max_d))
            {
                visible = false;
            }
        }
    }
    if (!visible)
    {
        return;
    }
    uint4 batch = gpu_batches.batches[batch_id];
    uint cmd_idx = _24.u_counts.w + batch_id;
    uint _190 = atomic_fetch_add_explicit((device atomic_uint*)&gpu_indirect.words[(cmd_idx * 5u) + 1u], 1u, memory_order_relaxed);
    uint slot = _190;
    if (slot < batch.y)
    {
        gpu_visible.indices[(_24.u_offsets.x + batch.x) + slot] = idx;
    }
}

