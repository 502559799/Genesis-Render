#pragma clang diagnostic ignored "-Wmissing-prototypes"

#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

struct PushConstants
{
    float4 base_color;
    float4 material;
};

struct main0_out
{
    float4 out_position [[color(0)]];
    float4 out_normal [[color(1)]];
    float4 out_albedo [[color(2)]];
    float4 out_material [[color(3)]];
};

struct main0_in
{
    float3 v_world_position [[user(locn0)]];
    float3 v_world_normal [[user(locn1)]];
};

// Implementation of the GLSL mod() function, which is slightly different than Metal fmod()
template<typename Tx, typename Ty>
inline Tx mod(Tx x, Ty y)
{
    return x - y * floor(x / y);
}

fragment main0_out main0(main0_in in [[stage_in]], constant PushConstants& push_constants [[buffer(24)]])
{
    main0_out out = {};
    float3 albedo = push_constants.base_color.xyz;
    if (push_constants.material.z > 0.5)
    {
        float checker = mod(floor(in.v_world_position.x) + floor(in.v_world_position.z), 2.0);
        albedo = mix(albedo * 0.3499999940395355224609375, albedo, float3(checker));
    }
    out.out_position = float4(in.v_world_position, 1.0);
    out.out_normal = float4(normalize(in.v_world_normal), 1.0);
    out.out_albedo = float4(albedo, 1.0);
    out.out_material = float4(push_constants.material.x, push_constants.material.y, 0.0, 1.0);
    return out;
}
