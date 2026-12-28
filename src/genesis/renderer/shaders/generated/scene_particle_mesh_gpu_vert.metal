#pragma clang diagnostic ignored "-Wmissing-prototypes"

#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

struct BatchParams
{
    float4x4 u_batch_view_proj;
    float4 u_batch_params;
    float4 u_batch_cutout;
    float4 u_batch_extra;
};

struct LiveParticle
{
    float4 position_size;
    float4 velocity_life;
    float4 color;
    float4 spin;
    uint4 ticks;
};

struct LiveParticle_1
{
    float4 position_size;
    float4 velocity_life;
    float4 color;
    float4 spin;
    uint4 ticks;
};

struct ParticleInstances
{
    LiveParticle_1 data[1];
};

struct main0_out
{
    float2 v_uv [[user(locn0)]];
    float4 v_color [[user(locn1)]];
    float4 v_params [[user(locn2)]];
    float4 v_outline [[user(locn3)]];
    float4 gl_Position [[position]];
};

struct main0_in
{
    float3 a_position [[attribute(0)]];
    float3 a_normal [[attribute(1)]];
    float2 a_uv [[attribute(3)]];
};

static inline __attribute__((always_inline))
float3 rotateParticle(thread const float3& v, thread const float3& axis, thread const float& c, thread const float& s)
{
    return ((v * c) + (cross(axis, v) * s)) + ((axis * dot(axis, v)) * (1.0 - c));
}

static inline __attribute__((always_inline))
void meshVertex(thread const float4& position_size, thread const float4& color, thread const float& spin, thread float3& a_position, constant BatchParams& _64, thread float3& a_normal, thread float4& v_color, thread float2& v_uv, thread float2& a_uv, thread float4& v_params, thread float4& v_outline, thread float4& gl_Position)
{
    float3 axis = float3(0.415775358676910400390625, 0.86619865894317626953125, 0.2771835625171661376953125);
    float c = cos(spin);
    float s = sin(spin);
    float3 local = (a_position - _64.u_batch_params.xyz) * (_64.u_batch_params.w * position_size.w);
    float3 param = local;
    float3 param_1 = axis;
    float param_2 = c;
    float param_3 = s;
    float3 pos = position_size.xyz + rotateParticle(param, param_1, param_2, param_3);
    float3 param_4 = a_normal;
    float3 param_5 = axis;
    float param_6 = c;
    float param_7 = s;
    float3 normal = rotateParticle(param_4, param_5, param_6, param_7);
    float light = 0.319999992847442626953125 + (0.680000007152557373046875 * fast::max(0.0, dot(normal, float3(-0.410364687442779541015625, 0.729537189006805419921875, 0.54715287685394287109375))));
    v_color = float4(color.xyz * light, color.w);
    v_uv = a_uv;
    v_params = float4(0.0, 0.0, _64.u_batch_extra.y, _64.u_batch_extra.z);
    v_outline = float4(0.0);
    gl_Position = _64.u_batch_view_proj * float4(pos, 1.0);
}

vertex main0_out main0(main0_in in [[stage_in]], constant BatchParams& _64 [[buffer(0)]], const device ParticleInstances& live [[buffer(8)]], uint gl_InstanceIndex [[instance_id]])
{
    main0_out out = {};
    uint _174 = uint(int(gl_InstanceIndex));
    LiveParticle p;
    p.position_size = live.data[_174].position_size;
    p.velocity_life = live.data[_174].velocity_life;
    p.color = live.data[_174].color;
    p.spin = live.data[_174].spin;
    p.ticks = live.data[_174].ticks;
    float4 param = p.position_size;
    float4 param_1 = p.color;
    float param_2 = p.spin.x;
    meshVertex(param, param_1, param_2, in.a_position, _64, in.a_normal, out.v_color, out.v_uv, in.a_uv, out.v_params, out.v_outline, out.gl_Position);
    out.gl_Position.y = -(out.gl_Position.y);    // Invert Y-axis for Metal
    return out;
}
