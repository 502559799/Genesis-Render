#pragma clang diagnostic ignored "-Wmissing-prototypes"
#pragma clang diagnostic ignored "-Wunused-variable"

#include <metal_stdlib>
#include <simd/simd.h>
#include <metal_atomic>

using namespace metal;

struct ParticleCommands
{
    uint4 counts;
    uint4 lengths;
    float4 settings;
    float4 colors[8];
    float4 curves[8];
    float4 speeds[8];
    uint4 data[1];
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

struct ParticleInput
{
    LiveParticle_1 data[1];
};

struct ParticleCounter
{
    uint next_slot;
};

struct ParticleOutput
{
    LiveParticle_1 data[1];
};

constant uint3 gl_WorkGroupSize [[maybe_unused]] = uint3(64u, 1u, 1u);

static inline __attribute__((always_inline))
float factor(thread const float& t, thread const float& left, thread const float& right)
{
    return fast::clamp((t - left) / fast::max(9.9999999747524270787835121154785e-07, right - left), 0.0, 1.0);
}

static inline __attribute__((always_inline))
float curve(thread const float& t, thread const bool& velocity, const device ParticleCommands& sim)
{
    uint _127;
    if (velocity)
    {
        _127 = ((device uint*)&sim.lengths)[2u];
    }
    else
    {
        _127 = ((device uint*)&sim.lengths)[1u];
    }
    uint n = _127;
    if (n == 0u)
    {
        return 1.0;
    }
    float2 _146;
    if (velocity)
    {
        _146 = sim.speeds[0].xy;
    }
    else
    {
        _146 = sim.curves[0].yz;
    }
    float2 a = _146;
    if (t <= a.x)
    {
        return a.y;
    }
    float2 _178;
    for (uint i = 1u; i < n; i++)
    {
        if (velocity)
        {
            _178 = sim.speeds[i].xy;
        }
        else
        {
            _178 = sim.curves[i].yz;
        }
        float2 b = _178;
        if (t <= b.x)
        {
            float param = t;
            float param_1 = a.x;
            float param_2 = b.x;
            return mix(a.y, b.y, factor(param, param_1, param_2));
        }
        a = b;
    }
    return a.y;
}

static inline __attribute__((always_inline))
float4 gradient(thread const float& t, const device ParticleCommands& sim)
{
    if (((device uint*)&sim.lengths)[0u] == 0u)
    {
        return float4(1.0);
    }
    if (t <= ((device float*)&sim.curves[0])[0u])
    {
        return sim.colors[0];
    }
    for (uint i = 1u; i < ((device uint*)&sim.lengths)[0u]; i++)
    {
        if (t <= ((device float*)&sim.curves[i])[0u])
        {
            float param = t;
            float param_1 = ((device float*)&sim.curves[i - 1u])[0u];
            float param_2 = ((device float*)&sim.curves[i])[0u];
            return mix(sim.colors[i - 1u], sim.colors[i], float4(factor(param, param_1, param_2)));
        }
    }
    return sim.colors[((device uint*)&sim.lengths)[0u] - 1u];
}

kernel void main0(const device ParticleCommands& sim [[buffer(0)]], const device ParticleInput& src [[buffer(1)]], device ParticleOutput& dst [[buffer(2)]], device ParticleCounter& counter [[buffer(3)]], uint3 gl_GlobalInvocationID [[thread_position_in_grid]])
{
    uint i = gl_GlobalInvocationID.x;
    uint count = ((device uint*)&sim.counts)[0u] + ((device uint*)&sim.counts)[1u];
    if (i >= count)
    {
        return;
    }
    uint first = 0u;
    LiveParticle p;
    if (i < ((device uint*)&sim.counts)[0u])
    {
        p.position_size = src.data[i].position_size;
        p.velocity_life = src.data[i].velocity_life;
        p.color = src.data[i].color;
        p.spin = src.data[i].spin;
        p.ticks = src.data[i].ticks;
    }
    else
    {
        uint b = ((((device uint*)&sim.counts)[2u] + i) - ((device uint*)&sim.counts)[0u]) * 4u;
        p.position_size = as_type<float4>(sim.data[b]);
        p.velocity_life = as_type<float4>(sim.data[b + 1u]);
        p.spin = as_type<float4>(sim.data[b + 2u]);
        p.ticks = sim.data[b + 3u];
        first = p.ticks.x;
        p.ticks.x = 0u;
    }
    if ((p.ticks.x + (((device uint*)&sim.counts)[2u] - first)) >= p.ticks.y)
    {
        return;
    }
    float3 pos = p.position_size.xyz;
    float3 v = p.velocity_life.xyz;
    float t = p.spin.z;
    for (uint k = first; k < ((device uint*)&sim.counts)[2u]; k++)
    {
        float4 gravity = as_type<float4>(sim.data[4u * k]);
        float4 origin = as_type<float4>(sim.data[(4u * k) + 1u]);
        float4 axis = as_type<float4>(sim.data[(4u * k) + 2u]);
        float4 noise_params = as_type<float4>(sim.data[(4u * k) + 3u]);
        float dt = noise_params.y;
        v += (gravity.xyz * dt);
        float3 d = pos - origin.xyz;
        bool _389 = origin.w != 0.0;
        bool _397;
        if (_389)
        {
            _397 = dot(d, d) > 9.9999999392252902907785028219223e-09;
        }
        else
        {
            _397 = _389;
        }
        if (_397)
        {
            v += (fast::normalize(d) * (origin.w * dt));
        }
        float3 tangent = cross(axis.xyz, d);
        bool _416 = axis.w != 0.0;
        bool _423;
        if (_416)
        {
            _423 = dot(tangent, tangent) > 9.9999999392252902907785028219223e-09;
        }
        else
        {
            _423 = _416;
        }
        if (_423)
        {
            v += (fast::normalize(tangent) * (axis.w * dt));
        }
        if (noise_params.z > 0.0)
        {
            float phase = (noise_params.x * noise_params.w) + (float(p.ticks.z) * 0.0061359000392258167266845703125);
            float3 q = pos * noise_params.w;
            float3 curl = sin(q.yzx + (float3(1.12999999523162841796875, 0.9700000286102294921875, -0.829999983310699462890625) * phase)) - cos(q.zxy + (float3(-0.790000021457672119140625, 1.21000003814697265625, 1.07000005245208740234375) * phase));
            v += (curl * ((noise_params.z * 0.5) * dt));
        }
        v *= gravity.w;
        p.ticks.x++;
        t = fast::clamp((float(p.ticks.x) * dt) / p.velocity_life.w, 0.0, 1.0);
        float param = t;
        bool param_1 = true;
        pos += (v * (fast::max(0.0, curve(param, param_1, sim)) * dt));
        p.spin.x += (p.spin.y * dt);
    }
    p.spin.z = t;
    float param_2 = t;
    p.color = gradient(param_2, sim);
    float param_3 = t;
    bool param_4 = false;
    float size = fast::max(0.0, ((device float*)&sim.settings)[0u] * curve(param_3, param_4, sim));
    p.position_size = float4(pos, (p.color.w > 0.001000000047497451305389404296875) ? size : 0.0);
    p.velocity_life.x = v.x;
    p.velocity_life.y = v.y;
    p.velocity_life.z = v.z;
    uint slot = i;
    if (count != ((device uint*)&sim.counts)[3u])
    {
        uint _574 = atomic_fetch_add_explicit((device atomic_uint*)&counter.next_slot, 1u, memory_order_relaxed);
        slot = _574;
    }
    if (slot < ((device uint*)&sim.counts)[3u])
    {
        dst.data[slot].position_size = p.position_size;
        dst.data[slot].velocity_life = p.velocity_life;
        dst.data[slot].color = p.color;
        dst.data[slot].spin = p.spin;
        dst.data[slot].ticks = p.ticks;
    }
}
