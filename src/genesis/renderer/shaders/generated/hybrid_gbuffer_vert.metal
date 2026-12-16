#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

struct HybridInstanceData
{
    float4x4 world;
    float4x4 inverse_world;
    float4 tint;
    float4 material;
};

struct HybridInstanceData_1
{
    float4x4 world;
    float4x4 inverse_world;
    float4 tint;
    float4 material;
};

struct HybridInstances
{
    HybridInstanceData_1 entries[64];
};

struct HybridFrame
{
    float4x4 view_projection;
};

struct main0_out
{
    float3 v_world_position [[user(locn0)]];
    float3 v_world_normal [[user(locn1)]];
    float4 v_instance_tint [[user(locn2)]];
    float3 v_instance_material [[user(locn3)]];
    float4 gl_Position [[position]];
};

struct main0_in
{
    float3 a_position [[attribute(0)]];
    float3 a_normal [[attribute(1)]];
};

vertex main0_out main0(main0_in in [[stage_in]], constant HybridFrame& frame [[buffer(0)]], constant HybridInstances& scene_instances [[buffer(13)]], uint gl_InstanceIndex [[instance_id]])
{
    main0_out out = {};
    int index = int(gl_InstanceIndex);
    HybridInstanceData instance;
    instance.world = scene_instances.entries[index].world;
    instance.inverse_world = scene_instances.entries[index].inverse_world;
    instance.tint = scene_instances.entries[index].tint;
    instance.material = scene_instances.entries[index].material;
    out.v_world_position = (instance.world * float4(in.a_position, 1.0)).xyz;
    out.v_instance_tint = instance.tint;
    out.v_instance_material = instance.material.xyz;
    out.v_world_normal = transpose(float3x3(instance.inverse_world[0].xyz, instance.inverse_world[1].xyz, instance.inverse_world[2].xyz)) * in.a_normal;
    out.gl_Position = frame.view_projection * float4(out.v_world_position, 1.0);
    out.gl_Position.y = -(out.gl_Position.y);    // Invert Y-axis for Metal
    return out;
}

