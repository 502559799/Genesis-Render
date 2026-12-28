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
    float4 v_params [[user(locn2)]];
};

static inline __attribute__((always_inline))
float gsEyeDistance(thread const float& z, thread const float4& coeff)
{
    return (-((z * coeff.x) + coeff.y)) / ((z * coeff.z) + coeff.w);
}

static inline __attribute__((always_inline))
float gsDepthFade(thread const float& scene, thread const float& fragment0, thread const float& _distance, thread const float4& coeff)
{
    if (scene >= 1.0)
    {
        return 1.0;
    }
    if (_distance <= 0.0)
    {
        return float(scene >= fragment0);
    }
    float param = scene;
    float4 param_1 = coeff;
    float param_2 = fragment0;
    float4 param_3 = coeff;
    return fast::clamp((gsEyeDistance(param, param_1) - gsEyeDistance(param_2, param_3)) / _distance, 0.0, 1.0);
}

fragment main0_out main0(main0_in in [[stage_in]], constant ParticleDepth& _91 [[buffer(3)]], texture2d<float> u_batch_texture [[texture(1)]], texture2d<float> u_scene_depth [[texture(2)]], sampler u_batch_textureSmplr [[sampler(1)]], sampler u_scene_depthSmplr [[sampler(2)]], float4 gl_FragCoord [[position]])
{
    main0_out out = {};
    float scene = u_scene_depth.sample(u_scene_depthSmplr, (gl_FragCoord.xy * _91.u_depth_params.xy), level(0.0)).x;
    float param = scene;
    float param_1 = gl_FragCoord.z;
    float param_2 = _91.u_depth_params.z;
    float4 param_3 = _91.u_depth_coeff;
    float fade = gsDepthFade(param, param_1, param_2, param_3);
    if (fade <= 0.001000000047497451305389404296875)
    {
        discard_fragment();
    }
    float a = (u_batch_texture.sample(u_batch_textureSmplr, in.v_uv).w * in.v_color.w) * fade;
    bool _140 = in.v_params.z > 0.0;
    bool _147;
    if (_140)
    {
        _147 = a <= in.v_params.z;
    }
    else
    {
        _147 = _140;
    }
    if (_147)
    {
        discard_fragment();
    }
    float _155;
    if (in.v_params.w > 0.0)
    {
        _155 = in.v_params.w;
    }
    else
    {
        _155 = 1.0;
    }
    float w = _155;
    out.out_color = float4(w, (a <= 0.00999999977648258209228515625) ? w : 0.0, 1.0, 1.0);
    return out;
}
