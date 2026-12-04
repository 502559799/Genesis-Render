#pragma clang diagnostic ignored "-Wmissing-prototypes"
#pragma clang diagnostic ignored "-Wmissing-braces"

#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

template<typename T, size_t Num>
struct spvUnsafeArray
{
    T elements[Num ? Num : 1];

    thread T& operator [] (size_t pos) thread
    {
        return elements[pos];
    }
    constexpr const thread T& operator [] (size_t pos) const thread
    {
        return elements[pos];
    }

    device T& operator [] (size_t pos) device
    {
        return elements[pos];
    }
    constexpr const device T& operator [] (size_t pos) const device
    {
        return elements[pos];
    }

    constexpr const constant T& operator [] (size_t pos) const constant
    {
        return elements[pos];
    }

    threadgroup T& operator [] (size_t pos) threadgroup
    {
        return elements[pos];
    }
    constexpr const threadgroup T& operator [] (size_t pos) const threadgroup
    {
        return elements[pos];
    }
};

// Implementation of the GLSL mod() function, which is slightly different than Metal fmod()
template<typename Tx, typename Ty>
inline Tx mod(Tx x, Ty y)
{
    return x - y * floor(x / y);
}

struct Hit
{
    float t;
    float3 normal;
    float3 bary;
    uint primitive;
};

struct HybridTraceParams
{
    uint4 sizes;
    float4 camera_pos;
    float4 sun_direction;
    float4 settings;
};

struct HybridIndices
{
    uint data[1];
};

struct HybridVertices
{
    float data[1];
};

struct BVHNode
{
    float3 bounds_min;
    uint left_first;
    float3 bounds_max;
    uint count;
};

struct BVHNode_1
{
    packed_float3 bounds_min;
    uint left_first;
    packed_float3 bounds_max;
    uint count;
};

struct HybridBVHNodes
{
    BVHNode_1 data[1];
};

struct HybridPrimitiveOrder
{
    uint data[1];
};

struct HybridPrimitiveMaterials
{
    float4 data[1];
};

struct HybridRawOutput
{
    float4 data[1];
};

constant uint3 gl_WorkGroupSize [[maybe_unused]] = uint3(8u, 8u, 1u);

static inline __attribute__((always_inline))
float3 sky(thread const float2& uv)
{
    return mix(float3(0.100000001490116119384765625, 0.1599999964237213134765625, 0.25), float3(0.319999992847442626953125, 0.4799999892711639404296875, 0.699999988079071044921875), float3(uv.y));
}

static inline __attribute__((always_inline))
bool slabIntersect(thread const float3& ro, thread const float3& rd, thread const float3& bmin, thread const float3& bmax, thread const float& t_max)
{
    float3 safe_dir = rd + (float3(rd == float3(0.0)) * 9.9999999392252902907785028219223e-09);
    float3 inv_dir = float3(1.0) / safe_dir;
    float3 a = (bmin - ro) * inv_dir;
    float3 b = (bmax - ro) * inv_dir;
    float3 lo = fast::min(a, b);
    float3 hi = fast::max(a, b);
    float near_t = fast::max(fast::max(lo.x, lo.y), fast::max(lo.z, 0.001000000047497451305389404296875));
    float far_t = fast::min(fast::min(hi.x, hi.y), fast::min(hi.z, t_max));
    return near_t <= far_t;
}

static inline __attribute__((always_inline))
uint readIndex(thread const uint& index, constant HybridTraceParams& params, const device HybridIndices& indices)
{
    if (params.sizes.w != 0u)
    {
        return indices.data[index];
    }
    uint packed_indices = indices.data[index >> 1u];
    uint _113;
    if ((index & 1u) != 0u)
    {
        _113 = packed_indices >> 16u;
    }
    else
    {
        _113 = packed_indices & 65535u;
    }
    return _113;
}

static inline __attribute__((always_inline))
float3 vertexPosition(thread const uint& vertex0, const device HybridVertices& vertices)
{
    uint base = vertex0 * 22u;
    return float3(vertices.data[base], vertices.data[base + 1u], vertices.data[base + 2u]);
}

static inline __attribute__((always_inline))
float3 vertexNormal(thread const uint& vertex0, const device HybridVertices& vertices)
{
    uint base = vertex0 * 22u;
    return float3(vertices.data[base + 3u], vertices.data[base + 4u], vertices.data[base + 5u]);
}

static inline __attribute__((always_inline))
bool triangleIntersect(thread const float3& ro, thread const float3& rd, thread const uint& primitive, thread Hit& hit, constant HybridTraceParams& params, const device HybridIndices& indices, const device HybridVertices& vertices)
{
    uint base = primitive * 3u;
    uint param = base;
    uint ia = readIndex(param, params, indices);
    uint param_1 = base + 1u;
    uint ib = readIndex(param_1, params, indices);
    uint param_2 = base + 2u;
    uint ic = readIndex(param_2, params, indices);
    uint param_3 = ia;
    float3 a = vertexPosition(param_3, vertices);
    uint param_4 = ib;
    float3 b = vertexPosition(param_4, vertices);
    uint param_5 = ic;
    float3 c = vertexPosition(param_5, vertices);
    float3 e1 = b - a;
    float3 e2 = c - a;
    float3 p = cross(rd, e2);
    float det = dot(e1, p);
    if (abs(det) < 9.9999999392252902907785028219223e-09)
    {
        return false;
    }
    float inv_det = 1.0 / det;
    float3 tv = ro - a;
    float u = dot(tv, p) * inv_det;
    if ((u < 0.0) || (u > 1.0))
    {
        return false;
    }
    float3 q = cross(tv, e1);
    float v = dot(rd, q) * inv_det;
    bool _318 = v < 0.0;
    bool _326;
    if (!_318)
    {
        _326 = (u + v) > 1.0;
    }
    else
    {
        _326 = _318;
    }
    if (_326)
    {
        return false;
    }
    float t = dot(e2, q) * inv_det;
    bool _337 = t <= 0.001000000047497451305389404296875;
    bool _345;
    if (!_337)
    {
        _345 = t >= hit.t;
    }
    else
    {
        _345 = _337;
    }
    if (_345)
    {
        return false;
    }
    hit.t = t;
    hit.bary = float3((1.0 - u) - v, u, v);
    uint param_6 = ia;
    uint param_7 = ib;
    uint param_8 = ic;
    hit.normal = fast::normalize(((vertexNormal(param_6, vertices) * hit.bary.x) + (vertexNormal(param_7, vertices) * hit.bary.y)) + (vertexNormal(param_8, vertices) * hit.bary.z));
    hit.primitive = primitive;
    return true;
}

static inline __attribute__((always_inline))
bool traceClosest(thread const float3& ro, thread const float3& rd, thread const float& t_max, thread Hit& hit, constant HybridTraceParams& params, const device HybridIndices& indices, const device HybridVertices& vertices, const device HybridBVHNodes& nodes, const device HybridPrimitiveOrder& primitive_order)
{
    hit.t = t_max;
    hit.normal = float3(0.0, 1.0, 0.0);
    hit.bary = float3(0.0);
    hit.primitive = 4294967295u;
    uint stack_size = 0u;
    uint _401 = stack_size;
    stack_size = _401 + uint(1);
    spvUnsafeArray<uint, 64> stack;
    stack[_401] = 0u;
    uint iterations = 0u;
    BVHNode node;
    for (;;)
    {
        bool _411 = stack_size > 0u;
        bool _418;
        if (_411)
        {
            uint _414 = iterations;
            iterations = _414 + uint(1);
            _418 = _414 < 4096u;
        }
        else
        {
            _418 = _411;
        }
        if (_418)
        {
            uint _420 = stack_size;
            uint _421 = _420 - uint(1);
            stack_size = _421;
            uint node_index = stack[_421];
            node.bounds_min = float3(nodes.data[node_index].bounds_min);
            node.left_first = nodes.data[node_index].left_first;
            node.bounds_max = float3(nodes.data[node_index].bounds_max);
            node.count = nodes.data[node_index].count;
            float3 param = ro;
            float3 param_1 = rd;
            float3 param_2 = node.bounds_min;
            float3 param_3 = node.bounds_max;
            float param_4 = hit.t;
            if (!slabIntersect(param, param_1, param_2, param_3, param_4))
            {
                continue;
            }
            if (node.count != 0u)
            {
                for (uint i = 0u; i < node.count; i++)
                {
                    uint primitive = primitive_order.data[node.left_first + i];
                    float3 param_5 = ro;
                    float3 param_6 = rd;
                    uint param_7 = primitive;
                    Hit param_8 = hit;
                    bool _496 = triangleIntersect(param_5, param_6, param_7, param_8, params, indices, vertices);
                    hit = param_8;
                }
            }
            else
            {
                if (stack_size < 62u)
                {
                    uint _506 = stack_size;
                    stack_size = _506 + uint(1);
                    stack[_506] = node.left_first + 1u;
                    uint _512 = stack_size;
                    stack_size = _512 + uint(1);
                    stack[_512] = node.left_first;
                }
            }
            continue;
        }
        else
        {
            break;
        }
    }
    return hit.primitive != 4294967295u;
}

static inline __attribute__((always_inline))
bool traceAny(thread const float3& ro, thread const float3& rd, thread const float& t_max, constant HybridTraceParams& params, const device HybridIndices& indices, const device HybridVertices& vertices, const device HybridBVHNodes& nodes, const device HybridPrimitiveOrder& primitive_order)
{
    float3 param = ro;
    float3 param_1 = rd;
    float param_2 = t_max;
    Hit param_3;
    bool _530 = traceClosest(param, param_1, param_2, param_3, params, indices, vertices, nodes, primitive_order);
    Hit hit = param_3;
    return _530;
}

static inline __attribute__((always_inline))
float hash12(thread const float2& p)
{
    float3 p3 = fract(p.xyx * 0.103100001811981201171875);
    p3 += float3(dot(p3, p3.yzx + float3(33.3300018310546875)));
    return fract((p3.x + p3.y) * p3.z);
}

static inline __attribute__((always_inline))
float3 directLight(thread const float3& p, thread const float3& n, thread const float3& albedo, thread const float& metallic, thread const float& shadow, constant HybridTraceParams& params)
{
    float3 sun = fast::normalize(params.sun_direction.xyz);
    float ndl = fast::max(dot(n, sun), 0.0);
    float3 view_dir = fast::normalize(params.camera_pos.xyz - p);
    float3 half_dir = fast::normalize(sun + view_dir);
    float spec_power = mix(96.0, 8.0, fast::clamp(1.0 - metallic, 0.0, 1.0));
    float spec = powr(fast::max(dot(n, half_dir), 0.0), spec_power) * mix(0.119999997317790985107421875, 0.800000011920928955078125, metallic);
    return (albedo * (0.119999997317790985107421875 + ((ndl * shadow) * params.sun_direction.w))) + float3(spec * shadow);
}

static inline __attribute__((always_inline))
float3 shadeHit(thread const float3& origin, thread const float3& direction, thread const Hit& hit, thread const bool& shadows, constant HybridTraceParams& params, const device HybridIndices& indices, const device HybridVertices& vertices, const device HybridBVHNodes& nodes, const device HybridPrimitiveOrder& primitive_order, const device HybridPrimitiveMaterials& primitive_materials)
{
    float3 p = origin + (direction * hit.t);
    float4 m = primitive_materials.data[hit.primitive];
    if (m.w < 0.0)
    {
        m.w = (-m.w) - 1.0;
        float4 _673 = m;
        float3 _675 = _673.xyz * mix(0.3499999940395355224609375, 1.0, mod(floor(p.x) + floor(p.z), 2.0));
        m.x = _675.x;
        m.y = _675.y;
        m.z = _675.z;
    }
    float visibility = 1.0;
    bool _701;
    if (shadows)
    {
        float3 param = p + (hit.normal * 0.01200000010430812835693359375);
        float3 param_1 = fast::normalize(params.sun_direction.xyz);
        float param_2 = 100.0;
        _701 = traceAny(param, param_1, param_2, params, indices, vertices, nodes, primitive_order);
    }
    else
    {
        _701 = shadows;
    }
    if (_701)
    {
        visibility = 0.180000007152557373046875;
    }
    float3 param_3 = p;
    float3 param_4 = hit.normal;
    float3 param_5 = m.xyz;
    float param_6 = m.w;
    float param_7 = visibility;
    return directLight(param_3, param_4, param_5, param_6, param_7, params);
}

kernel void main0(constant HybridTraceParams& params [[buffer(0)]], const device HybridVertices& vertices [[buffer(1)]], const device HybridIndices& indices [[buffer(2)]], const device HybridBVHNodes& nodes [[buffer(3)]], const device HybridPrimitiveOrder& primitive_order [[buffer(4)]], device HybridRawOutput& raw_output [[buffer(5)]], const device HybridPrimitiveMaterials& primitive_materials [[buffer(10)]], texture2d<float> u_gbuffer_position [[texture(6)]], texture2d<float> u_gbuffer_normal [[texture(7)]], texture2d<float> u_gbuffer_albedo [[texture(8)]], texture2d<float> u_gbuffer_material [[texture(9)]], sampler u_gbuffer_positionSmplr [[sampler(6)]], sampler u_gbuffer_normalSmplr [[sampler(7)]], sampler u_gbuffer_albedoSmplr [[sampler(8)]], sampler u_gbuffer_materialSmplr [[sampler(9)]], uint3 gl_GlobalInvocationID [[thread_position_in_grid]])
{
    uint x = gl_GlobalInvocationID.x;
    uint y = gl_GlobalInvocationID.y;
    uint width = params.sizes.x;
    uint height = params.sizes.y;
    if ((x >= width) || (y >= height))
    {
        return;
    }
    int2 pixel = int2(int(x), int(y));
    float4 albedo = u_gbuffer_albedo.read(uint2(pixel), 0);
    float2 uv = (float2(float(x), float(y)) + float2(0.5)) / float2(float(width), float(height));
    bool _781 = albedo.w < 0.5;
    bool _788;
    if (!_781)
    {
        _788 = params.sizes.z == 0u;
    }
    else
    {
        _788 = _781;
    }
    if (_788)
    {
        float2 param = uv;
        raw_output.data[(y * width) + x] = float4(sky(param), 1.0);
        return;
    }
    float3 p = u_gbuffer_position.read(uint2(pixel), 0).xyz;
    float3 n = fast::normalize(u_gbuffer_normal.read(uint2(pixel), 0).xyz);
    float4 material = u_gbuffer_material.read(uint2(pixel), 0);
    uint effects = uint(params.settings.z + 0.5);
    float3 sun = fast::normalize(params.sun_direction.xyz);
    float shadow = 1.0;
    bool _843 = (effects & 1u) != 0u;
    bool _856;
    if (_843)
    {
        float3 param_1 = p + (n * 0.00999999977648258209228515625);
        float3 param_2 = sun;
        float param_3 = 100.0;
        _856 = traceAny(param_1, param_2, param_3, params, indices, vertices, nodes, primitive_order);
    }
    else
    {
        _856 = _843;
    }
    if (_856)
    {
        shadow = 0.180000007152557373046875;
    }
    float ao = 1.0;
    if ((effects & 2u) != 0u)
    {
        float3 _871;
        if (abs(n.y) < 0.9900000095367431640625)
        {
            _871 = cross(float3(0.0, 1.0, 0.0), n);
        }
        else
        {
            _871 = float3(1.0, 0.0, 0.0);
        }
        float3 tangent = fast::normalize(_871);
        float3 bitangent = cross(n, tangent);
        float visibility = 0.0;
        float2 param_4 = float2(float(x), float(y));
        float angle_offset = hash12(param_4) * 6.283185482025146484375;
        for (uint s = 0u; s < 6u; s++)
        {
            float angle = angle_offset + (float(s) * 2.399962902069091796875);
            float z = 0.25 + ((0.75 * float(s + 1u)) / 6.0);
            float radius = sqrt(fast::max(0.0, 1.0 - (z * z)));
            float3 dir = fast::normalize(((tangent * (cos(angle) * radius)) + (bitangent * (sin(angle) * radius))) + (n * z));
            float3 param_5 = p + (n * 0.01200000010430812835693359375);
            float3 param_6 = dir;
            float param_7 = params.settings.x;
            if (!traceAny(param_5, param_6, param_7, params, indices, vertices, nodes, primitive_order))
            {
                visibility += 1.0;
            }
        }
        ao = mix(0.3499999940395355224609375, 1.0, visibility / 6.0);
    }
    float3 param_8 = p;
    float3 param_9 = n;
    float3 param_10 = albedo.xyz;
    float param_11 = material.x;
    float param_12 = shadow;
    float3 color = directLight(param_8, param_9, param_10, param_11, param_12, params) * ao;
    bool _986 = (effects & 8u) != 0u;
    bool _992;
    if (_986)
    {
        _992 = material.x < 1.0;
    }
    else
    {
        _992 = _986;
    }
    if (_992)
    {
        float3 _1000;
        if (abs(n.y) < 0.9900000095367431640625)
        {
            _1000 = cross(float3(0.0, 1.0, 0.0), n);
        }
        else
        {
            _1000 = float3(1.0, 0.0, 0.0);
        }
        float3 tangent_1 = fast::normalize(_1000);
        float3 bitangent_1 = cross(n, tangent_1);
        float3 origin = p + (n * 0.014999999664723873138427734375);
        float3 indirect = float3(0.0);
        float2 param_13 = float2(float(x), float(y));
        float phase = 6.283185482025146484375 * hash12(param_13);
        Hit param_17;
        for (uint i = 0u; i < 4u; i++)
        {
            float r = sqrt((float(i) + 0.5) / 4.0);
            float a = phase + (float(i) * 2.399962902069091796875);
            float3 dir_1 = ((tangent_1 * (r * cos(a))) + (bitangent_1 * (r * sin(a)))) + (n * sqrt(1.0 - (r * r)));
            float3 param_14 = origin;
            float3 param_15 = dir_1;
            float param_16 = 10.0;
            bool _1079 = traceClosest(param_14, param_15, param_16, param_17, params, indices, vertices, nodes, primitive_order);
            Hit bounced = param_17;
            if (_1079)
            {
                float3 param_18 = origin;
                float3 param_19 = dir_1;
                Hit param_20 = bounced;
                bool param_21 = (effects & 1u) != 0u;
                indirect += shadeHit(param_18, param_19, param_20, param_21, params, indices, vertices, nodes, primitive_order, primitive_materials);
            }
            else
            {
                float2 param_22 = float2(0.0, fast::clamp(dir_1.y, 0.0, 1.0));
                indirect += (sky(param_22) * 0.5);
            }
        }
        color += (((albedo.xyz * (1.0 - material.x)) * indirect) * 0.125);
    }
    bool _1122 = (effects & 4u) != 0u;
    bool _1129;
    if (_1122)
    {
        _1129 = material.x > 0.0500000007450580596923828125;
    }
    else
    {
        _1129 = _1122;
    }
    if (_1129)
    {
        float3 incoming = fast::normalize(p - params.camera_pos.xyz);
        float3 reflected_dir = reflect(incoming, n);
        float2 param_23 = uv;
        float3 reflected_color = sky(param_23);
        float3 param_24 = p + (n * 0.014999999664723873138427734375);
        float3 param_25 = reflected_dir;
        float param_26 = 100.0;
        Hit param_27;
        bool _1157 = traceClosest(param_24, param_25, param_26, param_27, params, indices, vertices, nodes, primitive_order);
        Hit reflected = param_27;
        if (_1157)
        {
            float3 param_28 = p + (n * 0.014999999664723873138427734375);
            float3 param_29 = reflected_dir;
            Hit param_30 = reflected;
            bool param_31 = (effects & 1u) != 0u;
            reflected_color = shadeHit(param_28, param_29, param_30, param_31, params, indices, vertices, nodes, primitive_order, primitive_materials);
        }
        color = mix(color, (reflected_color * albedo.xyz) * 1.35000002384185791015625, float3(fast::clamp(material.x * params.settings.y, 0.0, 0.85000002384185791015625)));
    }
    raw_output.data[(y * width) + x] = float4(fast::max(color, float3(0.0)), 1.0);
}
