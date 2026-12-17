/*
 * Genesis Render - P1-6 Native Metal 3 Hardware Object (Task) + Mesh Shader
 *
 * Executes real hardware amplification & meshlet shading on Apple Silicon
 * (MTLGPUFamilyApple7+ / Metal 3, macOS 13+):
 *   - object_main: 32 threads/group, performs per-meshlet 6-plane frustum
 *     culling and conservative normal-cone backface culling, compacts surviving
 *     meshlet IDs into on-chip object_data payload, updates GPU telemetry,
 *     and dynamically dispatches exact surviving mesh threadgroups.
 *   - mesh_main: 64 threads/group, reads raw engine Vertex buffer (88 bytes)
 *     directly with zero vertex-input assembly, transforms up to 64 vertices
 *     and unpacks up to 124 triangles per meshlet, feeding `scene/pbr_meshlet.frag`.
 */
#include <metal_stdlib>
#include <metal_atomic>
using namespace metal;

struct PerFrame
{
    float4x4 u_view;
    float4x4 u_projection;
    float4x4 u_view_projection;
    float4x4 u_inv_view_projection;
    float4x4 u_inv_view;
    float4 u_camera_position;
    float4 u_frame_params;
    float4 u_viewport_params;
    float4 u_backend_params;
};

struct Material
{
    float4 u_base_color_factor;
    float4 u_emissive_factor;
    float4 u_material_params0;
    float4 u_material_params1;
    float4 u_texture_mask;
    float4 u_material_extra;
    float4 u_uv_transform;
    float4 u_material_color2;
};

struct GpuMeshletDrawUBO
{
    float4x4 u_model;
    float4x4 u_normal_matrix;
    float4 u_cull_planes[6];
    float4 u_cull_camera; // xyz = cull camera pos, w = max abs scale
    uint4 u_counts;       // x = meshlet_count, y = flags, z = debug_mode, w = reserved
};

struct GpuMeshlet
{
    uint4 counts;       // x = vertex_offset, y = triangle_offset, z = vertex_count, w = triangle_count
    float4 bounds;      // xyz = local center, w = local radius
    float4 cone_apex;   // xyz = local apex, w = cone_cutoff (sin(alpha))
    float4 cone_axis_id;// xyz = local cone axis, w = float(meshlet_id)
};

struct MeshletPayload
{
    uint meshlet_indices[32];
};

struct MeshletVertexOut
{
    float3 v_world_position [[user(locn0)]];
    float3 v_normal         [[user(locn1)]];
    float4 v_tangent        [[user(locn2)]];
    float2 v_uv0            [[user(locn3)]];
    float2 v_uv1            [[user(locn4)]];
    float4 v_meshlet_info   [[user(locn5)]];
    float4 gl_Position      [[position]];
};

using GenesisMeshOutput = metal::mesh<MeshletVertexOut, void, 64, 124, metal::topology::triangle>;

[[object, max_total_threads_per_threadgroup(32), max_total_threadgroups_per_mesh_grid(32)]]
void object_main(
    constant GpuMeshletDrawUBO& u_draw [[buffer(16)]],
    const device GpuMeshlet* meshlets [[buffer(17)]],
    device atomic_uint* gpu_stats [[buffer(20)]],
    object_data MeshletPayload& payload [[payload]],
    mesh_grid_properties mgp,
    uint group_id [[threadgroup_position_in_grid]],
    uint tid [[thread_position_in_threadgroup]])
{
    threadgroup atomic_uint tg_visible;
    if (tid == 0u) atomic_store_explicit(&tg_visible, 0u, memory_order_relaxed);
    threadgroup_barrier(mem_flags::mem_threadgroup);

    uint idx = group_id * 32u + tid;
    if (idx < u_draw.u_counts.x)
    {
        GpuMeshlet m = meshlets[idx];
        uint t_cnt = m.counts.w;
        bool visible = (t_cnt > 0u);
        uint flags = u_draw.u_counts.y;

        float3 world_center = (u_draw.u_model * float4(m.bounds.xyz, 1.0f)).xyz;
        float world_radius = m.bounds.w * max(u_draw.u_cull_camera.w, 1e-4f);

        if (visible && (flags & 1u) != 0u && world_radius > 0.0f)
        {
            for (int i = 0; i < 6; ++i)
            {
                if (dot(u_draw.u_cull_planes[i].xyz, world_center) + u_draw.u_cull_planes[i].w < -world_radius)
                {
                    visible = false;
                    atomic_fetch_add_explicit(&gpu_stats[1], 1u, memory_order_relaxed);
                    break;
                }
            }
        }

        if (visible && (flags & 2u) != 0u && m.cone_apex.w < 0.999f)
        {
            float3x3 nm = float3x3(u_draw.u_normal_matrix[0].xyz,
                                   u_draw.u_normal_matrix[1].xyz,
                                   u_draw.u_normal_matrix[2].xyz);
            float3 raw_axis = nm * m.cone_axis_id.xyz;
            float axis_len2 = dot(raw_axis, raw_axis);
            if (axis_len2 > 1e-8f)
            {
                float3 world_axis = raw_axis * rsqrt(axis_len2);
                float3 v = world_center - u_draw.u_cull_camera.xyz;
                float dist = length(v);
                if (dot(v, world_axis) >= m.cone_apex.w * dist + world_radius)
                {
                    visible = false;
                    atomic_fetch_add_explicit(&gpu_stats[2], 1u, memory_order_relaxed);
                }
            }
        }

        if (visible)
        {
            uint slot = atomic_fetch_add_explicit(&tg_visible, 1u, memory_order_relaxed);
            payload.meshlet_indices[slot] = idx;
            atomic_fetch_add_explicit(&gpu_stats[0], 1u, memory_order_relaxed);
            atomic_fetch_add_explicit(&gpu_stats[3], t_cnt, memory_order_relaxed);
        }
    }

    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (tid == 0u)
    {
        uint count = atomic_load_explicit(&tg_visible, memory_order_relaxed);
        mgp.set_threadgroups_per_grid(uint3(count, 1u, 1u));
    }
}

[[mesh, max_total_threads_per_threadgroup(64)]]
void mesh_main(
    constant PerFrame& u_frame [[buffer(0)]],
    constant Material& u_mat [[buffer(8)]],
    constant GpuMeshletDrawUBO& u_draw [[buffer(16)]],
    const device GpuMeshlet* meshlets [[buffer(17)]],
    const device uint* meshlet_vertices [[buffer(18)]],
    const device uint* meshlet_triangles [[buffer(19)]],
    const device float* raw_vertices [[buffer(21)]],
    const object_data MeshletPayload& payload [[payload]],
    GenesisMeshOutput out_mesh,
    uint mesh_gid [[threadgroup_position_in_grid]],
    uint tid [[thread_position_in_threadgroup]])
{
    uint idx = payload.meshlet_indices[mesh_gid];
    GpuMeshlet m = meshlets[idx];
    uint v_cnt = min(m.counts.z, 64u);
    uint t_cnt = min(m.counts.w, 124u);

    float3x3 nm = float3x3(u_draw.u_normal_matrix[0].xyz,
                           u_draw.u_normal_matrix[1].xyz,
                           u_draw.u_normal_matrix[2].xyz);
    float debug_mode = float(u_draw.u_counts.z);

    // Evaluate exact per-meshlet normal-cone culling ratio against the active (or frozen) culling camera.
    // ratio >= 1.0 is mathematically identical to: dot(v, world_axis) >= cone_cutoff * dist + world_radius.
    float3 world_center = (u_draw.u_model * float4(m.bounds.xyz, 1.0f)).xyz;
    float world_radius = m.bounds.w * max(u_draw.u_cull_camera.w, 1e-4f);
    float3 raw_axis = nm * m.cone_axis_id.xyz;
    float axis_len2 = dot(raw_axis, raw_axis);
    bool cone_valid = ((u_draw.u_counts.y & 8u) != 0u) && (m.cone_apex.w < 0.999f) && (axis_len2 > 1e-8f);
    float cone_ratio = 0.0f;
    if (cone_valid)
    {
        float3 world_axis = raw_axis * rsqrt(axis_len2);
        float3 v = world_center - u_draw.u_cull_camera.xyz;
        float dist = length(v);
        cone_ratio = (dot(v, world_axis) + dist) / max(m.cone_apex.w * dist + world_radius + dist, 1e-4f);
    }
    float4 meshlet_info = float4(m.cone_axis_id.w, cone_valid ? 1.0f : 0.0f, debug_mode, cone_ratio);

    if (tid < v_cnt)
    {
        uint global_v = meshlet_vertices[m.counts.x + tid];
        uint base = global_v * 22u; // 88-byte Vertex = 22 floats
        float3 a_pos = float3(raw_vertices[base + 0u], raw_vertices[base + 1u], raw_vertices[base + 2u]);
        float3 a_nrm = float3(raw_vertices[base + 3u], raw_vertices[base + 4u], raw_vertices[base + 5u]);
        float4 a_tan = float4(raw_vertices[base + 6u], raw_vertices[base + 7u], raw_vertices[base + 8u], raw_vertices[base + 9u]);
        float2 a_uv0 = float2(raw_vertices[base + 10u], raw_vertices[base + 11u]);
        float2 a_uv1 = float2(raw_vertices[base + 12u], raw_vertices[base + 13u]);

        float4 world_pos = u_draw.u_model * float4(a_pos, 1.0f);
        float3 n = normalize(nm * a_nrm);
        float3 t = normalize(nm * a_tan.xyz);
        t = normalize(t - n * dot(n, t));

        float4 clip = u_frame.u_view_projection * world_pos;
        clip.y = -clip.y; // Metal clip Y flip matching engine convention

        MeshletVertexOut vo;
        vo.v_world_position = world_pos.xyz;
        vo.v_normal = n;
        vo.v_tangent = float4(t, a_tan.w);
        vo.v_uv0 = a_uv0 * u_mat.u_uv_transform.xy + u_mat.u_uv_transform.zw;
        vo.v_uv1 = a_uv1;
        vo.v_meshlet_info = meshlet_info;
        vo.gl_Position = clip;
        out_mesh.set_vertex(tid, vo);
    }

    for (uint t = tid; t < t_cnt; t += 64u)
    {
        uint packed = meshlet_triangles[m.counts.y + t];
        out_mesh.set_index(t * 3u + 0u, packed & 0xFFu);
        out_mesh.set_index(t * 3u + 1u, (packed >> 8u) & 0xFFu);
        out_mesh.set_index(t * 3u + 2u, (packed >> 16u) & 0xFFu);
    }

    if (tid == 0u) out_mesh.set_primitive_count(t_cnt);
}
