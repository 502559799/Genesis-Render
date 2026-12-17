#pragma clang diagnostic ignored "-Wunused-variable"

#include <metal_stdlib>
#include <simd/simd.h>
#include <metal_atomic>

using namespace metal;

struct GpuMeshletDrawUBO
{
    float4x4 u_model;
    float4x4 u_normal_matrix;
    float4 u_cull_planes[6];
    float4 u_cull_camera;
    uint4 u_counts;
};

struct GpuMeshlet
{
    uint4 counts;
    float4 bounds;
    float4 cone_apex;
    float4 cone_axis_id;
};

struct GpuMeshlet_1
{
    uint4 counts;
    float4 bounds;
    float4 cone_apex;
    float4 cone_axis_id;
};

struct GpuMeshlets
{
    GpuMeshlet_1 meshlets[1];
};

struct GpuMeshletIndirect
{
    uint words[1];
};

struct GpuMeshletTriangles
{
    uint triangles[1];
};

struct GpuMeshletOutIndices
{
    uint out_indices[1];
};

constant uint3 gl_WorkGroupSize [[maybe_unused]] = uint3(64u, 1u, 1u);

kernel void main0(constant GpuMeshletDrawUBO& _25 [[buffer(0)]], device GpuMeshlets& gpu_meshlets [[buffer(1)]], device GpuMeshletTriangles& gpu_triangles [[buffer(2)]], device GpuMeshletIndirect& gpu_indirect [[buffer(3)]], device GpuMeshletOutIndices& gpu_out_indices [[buffer(4)]], uint3 gl_GlobalInvocationID [[thread_position_in_grid]])
{
    uint idx = gl_GlobalInvocationID.x;
    if (idx >= _25.u_counts.x)
    {
        return;
    }
    GpuMeshlet m;
    m.counts = gpu_meshlets.meshlets[idx].counts;
    m.bounds = gpu_meshlets.meshlets[idx].bounds;
    m.cone_apex = gpu_meshlets.meshlets[idx].cone_apex;
    m.cone_axis_id = gpu_meshlets.meshlets[idx].cone_axis_id;
    uint v_off = m.counts.x;
    uint t_off = m.counts.y;
    uint t_cnt = m.counts.w;
    if (t_cnt == 0u)
    {
        return;
    }
    uint flags = _25.u_counts.y;
    uint ind_base = _25.u_counts.z;
    float3 world_center = (_25.u_model * float4(m.bounds.xyz, 1.0)).xyz;
    float world_radius = m.bounds.w * fast::max(_25.u_cull_camera.w, 9.9999997473787516355514526367188e-05);
    if (((flags & 1u) != 0u) && (world_radius > 0.0))
    {
        for (int i = 0; i < 6; i++)
        {
            if ((dot(_25.u_cull_planes[i].xyz, world_center) + _25.u_cull_planes[i].w) < (-world_radius))
            {
                uint _154 = atomic_fetch_add_explicit((device atomic_uint*)&gpu_indirect.words[ind_base + 6u], 1u, memory_order_relaxed);
                return;
            }
        }
    }
    bool _160 = (flags & 2u) != 0u;
    bool _167;
    if (_160)
    {
        _167 = m.cone_apex.w < 0.999000012874603271484375;
    }
    else
    {
        _167 = _160;
    }
    if (_167)
    {
        float3 raw_axis = float3x3(_25.u_normal_matrix[0].xyz, _25.u_normal_matrix[1].xyz, _25.u_normal_matrix[2].xyz) * m.cone_axis_id.xyz;
        float axis_len2 = dot(raw_axis, raw_axis);
        if (axis_len2 > 9.9999999392252902907785028219223e-09)
        {
            float3 world_axis = raw_axis * rsqrt(axis_len2);
            float3 v = world_center - _25.u_cull_camera.xyz;
            float dist = length(v);
            if (dot(v, world_axis) >= ((m.cone_apex.w * dist) + world_radius))
            {
                uint _224 = atomic_fetch_add_explicit((device atomic_uint*)&gpu_indirect.words[ind_base + 7u], 1u, memory_order_relaxed);
                return;
            }
        }
    }
    uint _232 = atomic_fetch_add_explicit((device atomic_uint*)&gpu_indirect.words[ind_base + 0u], t_cnt * 3u, memory_order_relaxed);
    uint index_start = _232;
    uint _237 = atomic_fetch_add_explicit((device atomic_uint*)&gpu_indirect.words[ind_base + 5u], 1u, memory_order_relaxed);
    uint _243 = atomic_fetch_add_explicit((device atomic_uint*)&gpu_indirect.words[ind_base + 8u], t_cnt, memory_order_relaxed);
    uint dst = _25.u_counts.w + index_start;
    for (uint t = 0u; t < t_cnt; t++)
    {
        uint _packed = gpu_triangles.triangles[t_off + t];
        uint i0 = _packed & 255u;
        uint i1 = (_packed >> 8u) & 255u;
        uint i2 = (_packed >> 16u) & 255u;
        gpu_out_indices.out_indices[(dst + (t * 3u)) + 0u] = v_off + i0;
        gpu_out_indices.out_indices[(dst + (t * 3u)) + 1u] = v_off + i1;
        gpu_out_indices.out_indices[(dst + (t * 3u)) + 2u] = v_off + i2;
    }
}

