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
    float4 sky_view;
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
float3 sky(thread const float& direction_y)
{
    return mix(float3(0.02500000037252902984619140625, 0.02999999932944774627685546875, 0.0500000007450580596923828125), float3(0.1599999964237213134765625, 0.319999992847442626953125, 0.62000000476837158203125), float3(fast::clamp((direction_y * 0.5) + 0.5, 0.0, 1.0)));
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
    uint _114;
    if ((index & 1u) != 0u)
    {
        _114 = packed_indices >> 16u;
    }
    else
    {
        _114 = packed_indices & 65535u;
    }
    return _114;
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
    bool _319 = v < 0.0;
    bool _327;
    if (!_319)
    {
        _327 = (u + v) > 1.0;
    }
    else
    {
        _327 = _319;
    }
    if (_327)
    {
        return false;
    }
    float t = dot(e2, q) * inv_det;
    bool _338 = t <= 0.001000000047497451305389404296875;
    bool _346;
    if (!_338)
    {
        _346 = t >= hit.t;
    }
    else
    {
        _346 = _338;
    }
    if (_346)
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
    uint _402 = stack_size;
    stack_size = _402 + uint(1);
    spvUnsafeArray<uint, 64> stack;
    stack[_402] = 0u;
    uint iterations = 0u;
    BVHNode node;
    for (;;)
    {
        bool _412 = stack_size > 0u;
        bool _419;
        if (_412)
        {
            uint _415 = iterations;
            iterations = _415 + uint(1);
            _419 = _415 < 4096u;
        }
        else
        {
            _419 = _412;
        }
        if (_419)
        {
            uint _421 = stack_size;
            uint _422 = _421 - uint(1);
            stack_size = _422;
            uint node_index = stack[_422];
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
                    bool _497 = triangleIntersect(param_5, param_6, param_7, param_8, params, indices, vertices);
                    hit = param_8;
                }
            }
            else
            {
                if (stack_size < 62u)
                {
                    uint _507 = stack_size;
                    stack_size = _507 + uint(1);
                    stack[_507] = node.left_first + 1u;
                    uint _513 = stack_size;
                    stack_size = _513 + uint(1);
                    stack[_513] = node.left_first;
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
    bool _531 = traceClosest(param, param_1, param_2, param_3, params, indices, vertices, nodes, primitive_order);
    Hit hit = param_3;
    return _531;
}

static inline __attribute__((always_inline))
float hash12(thread const float2& p)
{
    float3 p3 = fract(p.xyx * 0.103100001811981201171875);
    p3 += float3(dot(p3, p3.yzx + float3(33.3300018310546875)));
    return fract((p3.x + p3.y) * p3.z);
}

static inline __attribute__((always_inline))
float3 directLight(thread const float3& p, thread const float3& n, thread const float3& albedo, thread const float& metallic, thread const float& roughness, thread const float& shadow, constant HybridTraceParams& params)
{
    float3 sun = fast::normalize(params.sun_direction.xyz);
    float ndl = fast::max(dot(n, sun), 0.0);
    float3 half_dir = fast::normalize(sun + fast::normalize(params.camera_pos.xyz - p));
    float spec = powr(fast::max(dot(n, half_dir), 0.0), fast::max(4.0, 96.0 * (1.0 - roughness)));
    return (albedo * (float3(0.119999997317790985107421875, 0.14000000059604644775390625, 0.180000007152557373046875) + ((float3(1.0, 0.959999978542327880859375, 0.87999999523162841796875) * ndl) * shadow))) + (((float3(1.0, 0.959999978542327880859375, 0.87999999523162841796875) * spec) * (0.1500000059604644775390625 + (metallic * 0.800000011920928955078125))) * shadow);
}

static inline __attribute__((always_inline))
float3 shadeHit(thread const float3& origin, thread const float3& direction, thread const Hit& hit, thread const bool& shadows, constant HybridTraceParams& params, const device HybridIndices& indices, const device HybridVertices& vertices, const device HybridBVHNodes& nodes, const device HybridPrimitiveOrder& primitive_order, const device HybridPrimitiveMaterials& primitive_materials)
{
    float3 p = origin + (direction * hit.t);
    float4 m = primitive_materials.data[hit.primitive];
    if (m.w < 0.0)
    {
        m.w = (-m.w) - 1.0;
        float4 _678 = m;
        float3 _680 = _678.xyz * mix(0.3499999940395355224609375, 1.0, mod(floor(p.x) + floor(p.z), 2.0));
        m.x = _680.x;
        m.y = _680.y;
        m.z = _680.z;
    }
    float visibility = 1.0;
    bool _706;
    if (shadows)
    {
        float3 param = p + (hit.normal * 0.01200000010430812835693359375);
        float3 param_1 = fast::normalize(params.sun_direction.xyz);
        float param_2 = 100.0;
        _706 = traceAny(param, param_1, param_2, params, indices, vertices, nodes, primitive_order);
    }
    else
    {
        _706 = shadows;
    }
    if (_706)
    {
        visibility = 0.180000007152557373046875;
    }
    float3 param_3 = p;
    float3 param_4 = hit.normal;
    float3 param_5 = m.xyz;
    float param_6 = mod(m.w, 256.0) / 255.0;
    float param_7 = floor(m.w / 256.0) / 255.0;
    float param_8 = visibility;
    return directLight(param_3, param_4, param_5, param_6, param_7, param_8, params);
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
    bool _794 = albedo.w < 0.5;
    bool _801;
    if (!_794)
    {
        _801 = params.sizes.z == 0u;
    }
    else
    {
        _801 = _794;
    }
    if (_801)
    {
        float2 ray_xy = ((uv * 2.0) - float2(1.0)) * params.sky_view.zw;
        float ray_y = (params.sky_view.x + (params.sky_view.y * ray_xy.y)) * rsqrt(1.0 + dot(ray_xy, ray_xy));
        float param = ray_y;
        raw_output.data[(y * width) + x] = float4(sky(param), 1.0);
        return;
    }
    float3 p = u_gbuffer_position.read(uint2(pixel), 0).xyz;
    float3 n = fast::normalize(u_gbuffer_normal.read(uint2(pixel), 0).xyz);
    float4 material = u_gbuffer_material.read(uint2(pixel), 0);
    uint effects = uint(params.settings.z + 0.5);
    float3 sun = fast::normalize(params.sun_direction.xyz);
    float shadow = 1.0;
    bool _882 = (effects & 1u) != 0u;
    bool _895;
    if (_882)
    {
        float3 param_1 = p + (n * 0.00999999977648258209228515625);
        float3 param_2 = sun;
        float param_3 = 100.0;
        _895 = traceAny(param_1, param_2, param_3, params, indices, vertices, nodes, primitive_order);
    }
    else
    {
        _895 = _882;
    }
    if (_895)
    {
        shadow = 0.180000007152557373046875;
    }
    float ao = 1.0;
    if ((effects & 2u) != 0u)
    {
        float3 _910;
        if (abs(n.y) < 0.9900000095367431640625)
        {
            _910 = cross(float3(0.0, 1.0, 0.0), n);
        }
        else
        {
            _910 = float3(1.0, 0.0, 0.0);
        }
        float3 tangent = fast::normalize(_910);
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
        ao = mix(0.800000011920928955078125, 1.0, visibility / 6.0);
    }
    float3 param_8 = p;
    float3 param_9 = n;
    float3 param_10 = albedo.xyz;
    float param_11 = material.x;
    float param_12 = material.y;
    float param_13 = shadow;
    float3 color = directLight(param_8, param_9, param_10, param_11, param_12, param_13, params) * ao;
    bool _1029 = (effects & 8u) != 0u;
    bool _1035;
    if (_1029)
    {
        _1035 = material.x < 1.0;
    }
    else
    {
        _1035 = _1029;
    }
    if (_1035)
    {
        float3 _1043;
        if (abs(n.y) < 0.9900000095367431640625)
        {
            _1043 = cross(float3(0.0, 1.0, 0.0), n);
        }
        else
        {
            _1043 = float3(1.0, 0.0, 0.0);
        }
        float3 tangent_1 = fast::normalize(_1043);
        float3 bitangent_1 = cross(n, tangent_1);
        float3 origin = p + (n * 0.014999999664723873138427734375);
        float3 indirect = float3(0.0);
        float2 param_14 = float2(float(x), float(y));
        float phase = 6.283185482025146484375 * hash12(param_14);
        Hit param_18;
        for (uint i = 0u; i < 4u; i++)
        {
            float r = sqrt((float(i) + 0.5) / 4.0);
            float a = phase + (float(i) * 2.399962902069091796875);
            float3 dir_1 = ((tangent_1 * (r * cos(a))) + (bitangent_1 * (r * sin(a)))) + (n * sqrt(1.0 - (r * r)));
            float3 param_15 = origin;
            float3 param_16 = dir_1;
            float param_17 = 10.0;
            bool _1121 = traceClosest(param_15, param_16, param_17, param_18, params, indices, vertices, nodes, primitive_order);
            Hit bounced = param_18;
            if (_1121)
            {
                float3 param_19 = origin;
                float3 param_20 = dir_1;
                Hit param_21 = bounced;
                bool param_22 = (effects & 1u) != 0u;
                indirect += shadeHit(param_19, param_20, param_21, param_22, params, indices, vertices, nodes, primitive_order, primitive_materials);
            }
            else
            {
                float param_23 = dir_1.y;
                indirect += (sky(param_23) * 0.5);
            }
        }
        color += (((albedo.xyz * (1.0 - material.x)) * indirect) * 0.0350000001490116119384765625);
    }
    bool _1162 = (effects & 4u) != 0u;
    bool _1168;
    if (_1162)
    {
        _1168 = material.x > 0.0500000007450580596923828125;
    }
    else
    {
        _1168 = _1162;
    }
    if (_1168)
    {
        float3 incoming = fast::normalize(p - params.camera_pos.xyz);
        float3 reflected_dir = reflect(incoming, n);
        float param_24 = reflected_dir.y;
        float3 reflected_color = sky(param_24);
        float3 param_25 = p + (n * 0.014999999664723873138427734375);
        float3 param_26 = reflected_dir;
        float param_27 = 100.0;
        Hit param_28;
        bool _1197 = traceClosest(param_25, param_26, param_27, param_28, params, indices, vertices, nodes, primitive_order);
        Hit reflected = param_28;
        if (_1197)
        {
            float3 param_29 = p + (n * 0.014999999664723873138427734375);
            float3 param_30 = reflected_dir;
            Hit param_31 = reflected;
            bool param_32 = (effects & 1u) != 0u;
            reflected_color = shadeHit(param_29, param_30, param_31, param_32, params, indices, vertices, nodes, primitive_order, primitive_materials);
        }
        color = mix(color, reflected_color * albedo.xyz, float3(fast::clamp(material.x * params.settings.y, 0.0, 0.85000002384185791015625)));
    }
    raw_output.data[(y * width) + x] = float4(fast::max(color, float3(0.0)), 1.0);
}
