#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

struct main0_out
{
    float4 out_shadow_depth [[color(0)]];
};

fragment main0_out main0(float4 gl_FragCoord [[position]])
{
    main0_out out = {};
    out.out_shadow_depth = float4(gl_FragCoord.z, 0.0, 0.0, 1.0);
    return out;
}

