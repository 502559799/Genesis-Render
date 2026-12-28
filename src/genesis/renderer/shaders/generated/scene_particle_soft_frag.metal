#pragma clang diagnostic ignored "-Wmissing-prototypes"

#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

struct ParticleDepth
{
    float4 u_depth_coeff;
    float4 u_depth_params;
};

struct main0_out
{
    float4 out_color [[color(0)]];
};

struct main0_in
{
    float2 v_uv [[user(locn0)]];
    float4 v_color [[user(locn1)]];
};

static inline __attribute__((always_inline))
float eyeDistance(thread const float& z, constant ParticleDepth& _16)
{
    return (-((z * _16.u_depth_coeff.x) + _16.u_depth_coeff.y)) / ((z * _16.u_depth_coeff.z) + _16.u_depth_coeff.w);
}

fragment main0_out main0(main0_in in [[stage_in]], constant ParticleDepth& _16 [[buffer(3)]], texture2d<float> u_batch_texture [[texture(1)]], texture2d<float> u_scene_depth [[texture(2)]], sampler u_batch_textureSmplr [[sampler(1)]], sampler u_scene_depthSmplr [[sampler(2)]], float4 gl_FragCoord [[position]])
{
    main0_out out = {};
    float scene = u_scene_depth.sample(u_scene_depthSmplr, (gl_FragCoord.xy * _16.u_depth_params.xy), level(0.0)).x;
    float4 color = u_batch_texture.sample(u_batch_textureSmplr, in.v_uv) * in.v_color;
    float fade = float(scene >= gl_FragCoord.z);
    bool _83 = scene < 1.0;
    bool _89;
    if (_83)
    {
        _89 = _16.u_depth_params.z > 0.0;
    }
    else
    {
        _89 = _83;
    }
    if (_89)
    {
        float param = scene;
        float param_1 = gl_FragCoord.z;
        fade = fast::clamp((eyeDistance(param, _16) - eyeDistance(param_1, _16)) / _16.u_depth_params.z, 0.0, 1.0);
    }
    out.out_color = float4(color.xyz, color.w * fade);
    return out;
}
