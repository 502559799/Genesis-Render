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
    float4 v_instance_tint [[user(locn2)]];
    float3 v_instance_material [[user(locn3)]];
};

static inline __attribute__((always_inline))
float checkerFactor(thread const float2& position, thread const float2& footprint)
{
    float2 w = fast::max(footprint, float2(0.001000000047497451305389404296875));
    float2 a = abs((fract((position - (w * 0.5)) * 0.5) * 2.0) - float2(1.0));
    float2 b = abs((fract((position + (w * 0.5)) * 0.5) * 2.0) - float2(1.0));
    float2 average = fast::clamp((b - a) / w, float2(-1.0), float2(1.0));
    return 0.839999973773956298828125 - ((0.1599999964237213134765625 * average.x) * average.y);
}

fragment main0_out main0(main0_in in [[stage_in]], constant PushConstants& push_constants [[buffer(24)]])
{
    main0_out out = {};
    float3 albedo = push_constants.base_color.xyz * in.v_instance_tint.xyz;
    float3 surface = select(push_constants.material.xyz, in.v_instance_material, in.v_instance_material >= float3(0.0));
    float2 param = in.v_world_position.xz;
    float2 param_1 = fwidth(in.v_world_position.xz);
    float checker = checkerFactor(param, param_1);
    albedo *= mix(1.0, checker, step(0.5, surface.z));
    out.out_position = float4(in.v_world_position, 1.0);
    out.out_normal = float4(fast::normalize(in.v_world_normal), 1.0);
    out.out_albedo = float4(albedo, 1.0);
    out.out_material = float4(surface.xy, 0.0, 1.0);
    return out;
}

