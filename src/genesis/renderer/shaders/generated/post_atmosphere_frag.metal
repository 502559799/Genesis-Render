#pragma clang diagnostic ignored "-Wmissing-prototypes"

#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

struct Atmosphere
{
    float4x4 inv_vp;
    float4 eye_clip;
    float4 grid;
    float4 params;
    float4 layer;
    float4 sun;
    float4 light_color;
    float4 probes[864];
};

struct main0_out
{
    float4 out_color [[color(0)]];
};

struct main0_in
{
    float2 v_uv [[user(locn0)]];
};

static inline __attribute__((always_inline))
float3 worldAt(thread const float& d, constant Atmosphere& _40, thread float2& v_uv)
{
    float _63;
    if (_40.eye_clip.w > 0.5)
    {
        _63 = d;
    }
    else
    {
        _63 = (d * 2.0) - 1.0;
    }
    float4 h = _40.inv_vp * float4((v_uv * 2.0) - float2(1.0), _63, 1.0);
    return h.xyz / float3(fast::max(h.w, 9.9999999747524270787835121154785e-07));
}

static inline __attribute__((always_inline))
float3 bounce(thread const float3& world, thread const float3& n, constant Atmosphere& _40)
{
    float3 p = ((world - _40.grid.xyz) / float3(_40.grid.w)) + (n * 0.054999999701976776123046875);
    float3 limit = float3(5.0, 2.0, 5.0);
    float3 edge = fast::min(p, limit - p);
    float fade = smoothstep(-0.449999988079071044921875, 0.100000001490116119384765625, fast::min(edge.x, fast::min(edge.y, edge.z)));
    if (fade <= 0.0)
    {
        return float3(0.0);
    }
    float3 cell = fast::clamp(floor(p), float3(0.0), limit - float3(1.0));
    float3 f = fast::clamp(p - cell, float3(0.0), float3(1.0));
    float3 total = float3(0.0);
    float weights = 0.0;
    int3 face = int3(0, 1, 2) + (int3(step(float3(0.0), -n)) * int3(3));
    int _267;
    float _301;
    for (int i = 0; i < 8; i++)
    {
        float3 side = float3(float(i & 1), float((i >> 1) & 1), float((i >> 2) & 1));
        float3 q = cell + side;
        int b = 8 * int((q.x + (q.y * 6.0)) + (q.z * 18.0));
        float4 second = _40.probes[b + 6];
        if (second.w < 0.5)
        {
            continue;
        }
        float3 delta = p - q;
        float dist = fast::max(length(delta), 9.9999997473787516355514526367188e-05);
        float3 dir = delta / float3(dist);
        float3 w = mix(float3(1.0) - f, f, side);
        float facing = fast::clamp(0.5 - (0.5 * dot(n, dir)), 0.0, 1.0);
        float weight = ((w.x * w.y) * w.z) * (0.039999999105930328369140625 + (facing * facing));
        float3 a = abs(dir);
        if (a.x > a.y)
        {
            _267 = (a.x > a.z) ? 0 : 2;
        }
        else
        {
            _267 = (a.y > a.z) ? 1 : 2;
        }
        int axis = _267;
        bool neg = dir[axis] < 0.0;
        float mean = _40.probes[(b + axis) + (neg ? 3 : 0)].w;
        if (neg)
        {
            _301 = _40.probes[b + 7][axis];
        }
        else
        {
            _301 = second[axis];
        }
        float m2 = _301;
        float variance = fast::max(0.0024999999441206455230712890625, m2 - (mean * mean));
        float gap = fast::max((dist - mean) - 0.0599999986588954925537109375, 0.0);
        float visibility = variance / (variance + (gap * gap));
        weight *= ((visibility * visibility) * visibility);
        float3 irr = (((_40.probes[b + face.x].xyz * n.x) * n.x) + ((_40.probes[b + face.y].xyz * n.y) * n.y)) + ((_40.probes[b + face.z].xyz * n.z) * n.z);
        total += (irr * weight);
        weights += weight;
    }
    return total * (fade / fast::max(weights, 0.02500000037252902984619140625));
}

static inline __attribute__((always_inline))
float hash3(thread float3& p)
{
    p = fract(p * float3(0.103100001811981201171875, 0.10300000011920928955078125, 0.097300000488758087158203125));
    p += float3(dot(p, p.yzx + float3(33.3300018310546875)));
    return fract((p.x + p.y) * p.z);
}

static inline __attribute__((always_inline))
float volumeNoise(thread const float3& p)
{
    float3 i = floor(p);
    float3 f = fract(p);
    f = (f * f) * (float3(3.0) - (f * 2.0));
    float3 param = i;
    float _451 = hash3(param);
    float3 param_1 = i + float3(1.0, 0.0, 0.0);
    float _456 = hash3(param_1);
    float3 param_2 = i + float3(0.0, 1.0, 0.0);
    float _461 = hash3(param_2);
    float3 param_3 = i + float3(1.0, 1.0, 0.0);
    float _466 = hash3(param_3);
    float4 low = float4(_451, _456, _461, _466);
    float3 param_4 = i + float3(0.0, 0.0, 1.0);
    float _473 = hash3(param_4);
    float3 param_5 = i + float3(1.0, 0.0, 1.0);
    float _478 = hash3(param_5);
    float3 param_6 = i + float3(0.0, 1.0, 1.0);
    float _483 = hash3(param_6);
    float3 param_7 = i + float3(1.0);
    float _488 = hash3(param_7);
    float4 high = float4(_473, _478, _483, _488);
    float4 v = mix(low, high, float4(f.z));
    return mix(mix(v.x, v.y, f.x), mix(v.z, v.w, f.x), f.y);
}

static inline __attribute__((always_inline))
float cloud(thread const float3& pos, thread const float& footprint, constant Atmosphere& _40)
{
    float h = (pos.y - _40.layer.x) / 7.0;
    if ((h <= 0.0) || (h >= 1.0))
    {
        return 0.0;
    }
    float3 p = (pos * float3(0.1599999964237213134765625, 0.23999999463558197021484375, 0.1599999964237213134765625)) + float3(_40.layer.y, 0.0, _40.layer.y * 0.37000000476837158203125);
    float3 detail = float3(1.0) - smoothstep(float3(0.3499999940395355224609375), float3(1.10000002384185791015625), float3(0.3400000035762786865234375, 0.7200000286102294921875, 1.46000003814697265625) * footprint);
    float3 param = p;
    float field = 0.5 + (0.550000011920928955078125 * (volumeNoise(param) - 0.5));
    if (detail.x > 0.0)
    {
        float3 param_1 = p * 2.13000011444091796875;
        field += ((0.2599999904632568359375 * detail.x) * (volumeNoise(param_1) - 0.5));
    }
    if (detail.y > 0.0)
    {
        float3 param_2 = p * 4.5;
        field += ((0.12999999523162841796875 * detail.y) * (volumeNoise(param_2) - 0.5));
    }
    if (detail.z > 0.0)
    {
        float3 param_3 = p * 9.1000003814697265625;
        field += ((0.0599999986588954925537109375 * detail.z) * (volumeNoise(param_3) - 0.5));
    }
    float profile = smoothstep(0.0, 0.189999997615814208984375, h) * (1.0 - smoothstep(0.4799999892711639404296875, 1.0, h));
    return smoothstep(0.74500000476837158203125 - (_40.params.z * 0.550000011920928955078125), 0.87999999523162841796875 - (_40.params.z * 0.550000011920928955078125), field) * profile;
}

fragment main0_out main0(main0_in in [[stage_in]], constant Atmosphere& _40 [[buffer(0)]], texture2d<float> u_hdr_color [[texture(1)]], texture2d<float> u_scene_depth [[texture(2)]], sampler u_hdr_colorSmplr [[sampler(1)]], sampler u_scene_depthSmplr [[sampler(2)]], float4 gl_FragCoord [[position]])
{
    main0_out out = {};
    float depth = u_scene_depth.sample(u_scene_depthSmplr, in.v_uv, level(0.0)).x;
    float param = depth;
    float3 world = worldAt(param, _40, in.v_uv);
    float3 _664;
    if (_40.layer.z > 0.5)
    {
        float param_1 = 0.0;
        _664 = worldAt(param_1, _40, in.v_uv);
    }
    else
    {
        _664 = _40.eye_clip.xyz;
    }
    float3 origin = _664;
    float3 ray = world - origin;
    float distanceToScene = length(ray);
    ray /= float3(fast::max(distanceToScene, 9.9999997473787516355514526367188e-05));
    float3 norm = cross(dfdx(world), dfdy(world));
    norm *= rsqrt(fast::max(dot(norm, norm), 1.0000000458137049657431332655433e-18));
    if (dot(norm, ray) > 0.0)
    {
        norm = -norm;
    }
    float3 color = u_hdr_color.sample(u_hdr_colorSmplr, in.v_uv, level(0.0)).xyz;
    bool _716 = depth < 0.999998986721038818359375;
    bool _722;
    if (_716)
    {
        _722 = _40.params.x > 0.0;
    }
    else
    {
        _722 = _716;
    }
    bool _729;
    if (_722)
    {
        _729 = dot(norm, norm) > 0.5;
    }
    else
    {
        _729 = _722;
    }
    if (_729)
    {
        float3 tint = fast::clamp(float3(0.3499999940395355224609375) + sqrt(fast::max(color, float3(0.0))), float3(0.3499999940395355224609375), float3(1.0));
        float3 param_2 = world;
        float3 param_3 = norm;
        color += ((tint * _40.params.x) * bounce(param_2, param_3, _40));
    }
    float3 scatter = float3(0.0);
    float trans = 1.0;
    float mu = dot(ray, _40.sun.xyz);
    float phase = 0.63999998569488525390625 / powr(fast::max(1.36000001430511474609375 - (1.2000000476837158203125 * mu), 0.1599999964237213134765625), 1.5);
    float3 sunlight = _40.light_color.xyz * _40.sun.w;
    float3 air = float3(0.2599999904632568359375, 0.37999999523162841796875, 0.569999992847442626953125) + (sunlight * (0.0419999994337558746337890625 + (0.02199999988079071044921875 * phase)));
    float _793;
    if (depth >= 0.999998986721038818359375)
    {
        _793 = 150.0;
    }
    else
    {
        _793 = fast::min(distanceToScene, 150.0);
    }
    float endT = _793;
    float _806;
    if (abs(ray.y) > 9.9999997473787516355514526367188e-05)
    {
        _806 = ray.y;
    }
    else
    {
        _806 = (ray.y < 0.0) ? (-9.9999997473787516355514526367188e-05) : 9.9999997473787516355514526367188e-05;
    }
    float vertical = _806;
    float t0 = (_40.layer.x - origin.y) / vertical;
    float t1 = ((_40.layer.x + 7.0) - origin.y) / vertical;
    float start = fast::clamp(fast::min(t0, t1), 0.0, endT);
    float stop = fast::clamp(fast::max(t0, t1), 0.0, endT);
    bool hasLayer = (_40.params.z > 0.0) && (stop > start);
    if ((_40.params.y > 0.0) || hasLayer)
    {
        if (!hasLayer)
        {
            start = endT;
            stop = endT;
        }
        float _879;
        float _892;
        int _924;
        float _961;
        float _1010;
        for (int region = 0; region < 3; region++)
        {
            if (region == 0)
            {
                _879 = 0.0;
            }
            else
            {
                _879 = (region == 1) ? start : stop;
            }
            float lo = _879;
            if (region == 0)
            {
                _892 = start;
            }
            else
            {
                _892 = (region == 1) ? stop : endT;
            }
            float hi = _892;
            bool _905 = hi <= lo;
            bool _917;
            if (!_905)
            {
                bool _910 = region != 1;
                bool _916;
                if (_910)
                {
                    _916 = _40.params.y <= 0.0;
                }
                else
                {
                    _916 = _910;
                }
                _917 = _916;
            }
            else
            {
                _917 = _905;
            }
            if (_917)
            {
                continue;
            }
            if (region == 1)
            {
                _924 = int(_40.params.w);
            }
            else
            {
                _924 = max(4, int(_40.params.w * 0.5));
            }
            int count = _924;
            float ds = (hi - lo) / float(count);
            float phaseNoise = fract(52.98291778564453125 * fract(dot(gl_FragCoord.xy, float2(0.067110560834407806396484375, 0.005837149918079376220703125))));
            if (region == 1)
            {
                _961 = smoothstep(0.300000011920928955078125, 1.2999999523162841796875, ds);
            }
            else
            {
                _961 = 0.0;
            }
            float offset = mix(0.5, phaseNoise, _961);
            for (int i = 0; i < count; i++)
            {
                if (trans < 0.00999999977648258209228515625)
                {
                    break;
                }
                float t = lo + ((float(i) + offset) * ds);
                float3 pos = origin + (ray * t);
                float footprint = fast::max(ds, t * 0.02099999971687793731689453125);
                if (region == 1)
                {
                    float3 param_4 = pos;
                    float param_5 = footprint;
                    _1010 = cloud(param_4, param_5, _40);
                }
                else
                {
                    _1010 = 0.0;
                }
                float c = _1010;
                float mist = _40.params.y * exp((-fast::max(pos.y - _40.layer.w, -4.0)) * 0.2899999916553497314453125);
                if ((mist > 4.9999998736893758177757263183594e-05) && (ds < 5.0))
                {
                    float3 param_6 = (pos * 0.189999997615814208984375) + float3(_40.layer.y, 0.0, 0.0);
                    mist *= (1.0 + ((1.0 - smoothstep(1.5, 5.0, ds)) * (volumeNoise(param_6) - 0.5)));
                }
                float extinction = mist + (c * 0.949999988079071044921875);
                if (extinction < 9.9999997473787516355514526367188e-06)
                {
                    continue;
                }
                float3 source = air * mist;
                if (c > 0.0)
                {
                    float3 param_7 = pos + (_40.sun.xyz * 1.39999997615814208984375);
                    float param_8 = footprint;
                    float3 param_9 = pos + (_40.sun.xyz * 4.19999980926513671875);
                    float param_10 = footprint;
                    float shadow = exp(((-1.5) * cloud(param_7, param_8, _40)) - (2.7000000476837158203125 * cloud(param_9, param_10, _40)));
                    float3 lit = float3(0.100000001490116119384765625, 0.1599999964237213134765625, 0.2599999904632568359375) + ((sunlight * shadow) * (0.2899999916553497314453125 + (0.054999999701976776123046875 * phase)));
                    lit = mix(lit, air, float3(smoothstep(24.0, 90.0, t)));
                    source += ((lit * c) * 0.949999988079071044921875);
                }
                float absorb = 1.0 - exp((-extinction) * ds);
                scatter += ((source * (trans * absorb)) / float3(extinction));
                trans *= (1.0 - absorb);
            }
        }
    }
    out.out_color = float4(scatter + (color * trans), 1.0);
    return out;
}
