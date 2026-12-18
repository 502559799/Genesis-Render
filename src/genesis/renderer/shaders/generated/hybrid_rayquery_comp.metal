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
    uint instance_id;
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

struct HybridTLASNodes
{
    BVHNode_1 data[1];
};

struct HybridInstanceOrder
{
    uint data[1];
};

struct HybridInstanceData
{
    float4x4 world;
    float4x4 inverse_world;
    float4 tint;
    float4 material;
};

struct HybridInstances
{
    HybridInstanceData entries[64];
};

struct HybridPrimitiveMaterials
{
    float4 data[1];
};

struct HybridInstanceData_1
{
    float4x4 world;
    float4x4 inverse_world;
    float4 tint;
    float4 material;
};

struct HybridRawOutput
{
    float4 data[1];
};

constant uint3 gl_WorkGroupSize [[maybe_unused]] = uint3(8u, 8u, 1u);

static inline __attribute__((always_inline))
float3 sky(thread const float& direction_y)
{
    float3 horizon = float3(0.4099999964237213134765625, 0.4799999892711639404296875, 0.550000011920928955078125);
    return mix(horizon, float3(0.054999999701976776123046875, 0.12999999523162841796875, 0.2800000011920928955078125), float3(smoothstep(-0.119999997317790985107421875, 0.60000002384185791015625, direction_y)));
}

static inline __attribute__((always_inline))
float3 skyPixel(thread const uint2& p, constant HybridTraceParams& params)
{
    float2 uv = (float2(p) + float2(0.5)) / float2(params.sizes.xy);
    float2 ray_xy = ((uv * 2.0) - float2(1.0)) * params.sky_view.zw;
    float ray_y = (params.sky_view.x + (params.sky_view.y * ray_xy.y)) * rsqrt(1.0 + dot(ray_xy, ray_xy));
    float param = ray_y;
    return sky(param);
}

static inline __attribute__((always_inline))
float3 traceDisplay(thread const uint2& p, thread const float3& color, constant HybridTraceParams& params)
{
    if (params.camera_pos.w > 2.5)
    {
        bool _1114 = (p.x % 8u) == 0u;
        bool _1122;
        if (!_1114)
        {
            _1122 = (p.y % 8u) == 0u;
        }
        else
        {
            _1122 = _1114;
        }
        return mix(color, float3(1.0, 0.23000000417232513427734375, 0.02500000037252902984619140625), float3(_1122 ? 0.7400000095367431640625 : 0.1500000059604644775390625));
    }
    return color;
}

static inline __attribute__((always_inline))
uint effectMask(thread const uint& x, constant HybridTraceParams& params)
{
    bool _269 = params.settings.w > 0.5;
    bool _280;
    if (_269)
    {
        _280 = x < (params.sizes.x / 2u);
    }
    else
    {
        _280 = _269;
    }
    if (_280)
    {
        return 0u;
    }
    return uint(params.settings.z + 0.5);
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
    uint _353;
    if ((index & 1u) != 0u)
    {
        _353 = packed_indices >> 16u;
    }
    else
    {
        _353 = packed_indices & 65535u;
    }
    return _353;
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
    bool _554 = v < 0.0;
    bool _562;
    if (!_554)
    {
        _562 = (u + v) > 1.0;
    }
    else
    {
        _562 = _554;
    }
    if (_562)
    {
        return false;
    }
    float t = dot(e2, q) * inv_det;
    bool _573 = t <= 0.001000000047497451305389404296875;
    bool _581;
    if (!_573)
    {
        _581 = t >= hit.t;
    }
    else
    {
        _581 = _573;
    }
    if (_581)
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
bool traceBLAS(thread const float3& ro, thread const float3& rd, thread const bool& any_hit, thread Hit& hit, constant HybridTraceParams& params, const device HybridIndices& indices, const device HybridVertices& vertices, const device HybridBVHNodes& nodes, const device HybridPrimitiveOrder& primitive_order)
{
    uint count = 1u;
    spvUnsafeArray<uint, 65> stack;
    stack[0] = 0u;
    bool found = false;
    BVHNode node;
    while (count != 0u)
    {
        uint _645 = count;
        uint _646 = _645 - uint(1);
        count = _646;
        node.bounds_min = float3(nodes.data[stack[_646]].bounds_min);
        node.left_first = nodes.data[stack[_646]].left_first;
        node.bounds_max = float3(nodes.data[stack[_646]].bounds_max);
        node.count = nodes.data[stack[_646]].count;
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
                float3 param_5 = ro;
                float3 param_6 = rd;
                uint param_7 = primitive_order.data[node.left_first + i];
                Hit param_8 = hit;
                bool _710 = triangleIntersect(param_5, param_6, param_7, param_8, params, indices, vertices);
                hit = param_8;
                if (_710)
                {
                    if (any_hit)
                    {
                        return true;
                    }
                    found = true;
                }
            }
        }
        else
        {
            uint _721 = count;
            count = _721 + uint(1);
            stack[_721] = node.left_first + 1u;
            uint _727 = count;
            count = _727 + uint(1);
            stack[_727] = node.left_first;
        }
    }
    return found;
}

static inline __attribute__((always_inline))
bool traverseScene(thread const float3& ro, thread const float3& rd, thread const float& t_max, thread const bool& any_hit, thread Hit& hit, constant HybridTraceParams& params, const device HybridIndices& indices, const device HybridVertices& vertices, const device HybridBVHNodes& nodes, const device HybridPrimitiveOrder& primitive_order, const device HybridTLASNodes& top_nodes, const device HybridInstanceOrder& instance_order, constant HybridInstances& scene_instances)
{
    hit.t = t_max;
    hit.primitive = 4294967295u;
    uint count = 1u;
    spvUnsafeArray<uint, 65> stack;
    stack[0] = 0u;
    BVHNode node;
    while (count != 0u)
    {
        uint _754 = count;
        uint _755 = _754 - uint(1);
        count = _755;
        node.bounds_min = float3(top_nodes.data[stack[_755]].bounds_min);
        node.left_first = top_nodes.data[stack[_755]].left_first;
        node.bounds_max = float3(top_nodes.data[stack[_755]].bounds_max);
        node.count = top_nodes.data[stack[_755]].count;
        float3 param = ro;
        float3 param_1 = rd;
        float3 param_2 = node.bounds_min;
        float3 param_3 = node.bounds_max;
        float param_4 = hit.t;
        if (!slabIntersect(param, param_1, param_2, param_3, param_4))
        {
            continue;
        }
        if (node.count == 0u)
        {
            uint _791 = count;
            count = _791 + uint(1);
            stack[_791] = node.left_first + 1u;
            uint _797 = count;
            count = _797 + uint(1);
            stack[_797] = node.left_first;
            continue;
        }
        for (uint i = 0u; i < node.count; i++)
        {
            uint index = instance_order.data[node.left_first + i];
            float4x4 inv = scene_instances.entries[index].inverse_world;
            float3 param_5 = (inv * float4(ro, 1.0)).xyz;
            float3 param_6 = float3x3(inv[0].xyz, inv[1].xyz, inv[2].xyz) * rd;
            bool param_7 = any_hit;
            Hit param_8 = hit;
            bool _862 = traceBLAS(param_5, param_6, param_7, param_8, params, indices, vertices, nodes, primitive_order);
            hit = param_8;
            if (_862)
            {
                if (any_hit)
                {
                    return true;
                }
                hit.instance_id = index;
                hit.normal = fast::normalize(transpose(float3x3(inv[0].xyz, inv[1].xyz, inv[2].xyz)) * hit.normal);
            }
        }
    }
    return hit.primitive != 4294967295u;
}

static inline __attribute__((always_inline))
bool traceAny(thread const float3& ro, thread const float3& rd, thread const float& t_max, constant HybridTraceParams& params, const device HybridIndices& indices, const device HybridVertices& vertices, const device HybridBVHNodes& nodes, const device HybridPrimitiveOrder& primitive_order, const device HybridTLASNodes& top_nodes, const device HybridInstanceOrder& instance_order, constant HybridInstances& scene_instances)
{
    float3 param = ro;
    float3 param_1 = rd;
    float param_2 = t_max;
    bool param_3 = true;
    Hit param_4;
    bool _914 = traverseScene(param, param_1, param_2, param_3, param_4, params, indices, vertices, nodes, primitive_order, top_nodes, instance_order, scene_instances);
    Hit hit = param_4;
    return _914;
}

static inline __attribute__((always_inline))
float hash12(thread const float2& p)
{
    float3 p3 = fract(p.xyx * 0.103100001811981201171875);
    p3 += float3(dot(p3, p3.yzx + float3(33.3300018310546875)));
    return fract((p3.x + p3.y) * p3.z);
}

static inline __attribute__((always_inline))
float3 directLight(thread const float3& view, thread const float3& n, thread const float3& albedo, thread const float& metallic, thread const float& roughness, thread const float& shadow, constant HybridTraceParams& params)
{
    float3 sun = fast::normalize(params.sun_direction.xyz);
    float ndl = fast::max(dot(n, sun), 0.0);
    float ndh = fast::max(dot(n, fast::normalize(sun + view)), 0.0);
    float gloss = mix(180.0, 7.0, roughness * roughness);
    float3 f0 = mix(float3(0.04500000178813934326171875), albedo, float3(metallic));
    float3 spec = (f0 * powr(ndh, gloss)) * mix(1.60000002384185791015625, 0.3499999940395355224609375, roughness);
    return ((albedo * (float3(0.104999996721744537353515625, 0.14000000059604644775390625, 0.20000000298023223876953125) + ((float3(1.0, 0.930000007152557373046875, 0.790000021457672119140625) * ndl) * shadow))) * (1.0 - (0.64999997615814208984375 * metallic))) + ((float3(1.0, 0.930000007152557373046875, 0.790000021457672119140625) * spec) * shadow);
}

static inline __attribute__((always_inline))
bool traceClosest(thread const float3& ro, thread const float3& rd, thread const float& t_max, thread Hit& hit, constant HybridTraceParams& params, const device HybridIndices& indices, const device HybridVertices& vertices, const device HybridBVHNodes& nodes, const device HybridPrimitiveOrder& primitive_order, const device HybridTLASNodes& top_nodes, const device HybridInstanceOrder& instance_order, constant HybridInstances& scene_instances)
{
    float3 param = ro;
    float3 param_1 = rd;
    float param_2 = t_max;
    bool param_3 = false;
    Hit param_4;
    bool _901 = traverseScene(param, param_1, param_2, param_3, param_4, params, indices, vertices, nodes, primitive_order, top_nodes, instance_order, scene_instances);
    hit = param_4;
    return _901;
}

static inline __attribute__((always_inline))
float checkerFactor(thread const float2& position, thread const float2& footprint)
{
    float2 w = fast::max(footprint, float2(0.001000000047497451305389404296875));
    float2 a = abs((fract((position - (w * 0.5)) * 0.5) * 2.0) - float2(1.0));
    float2 b = abs((fract((position + (w * 0.5)) * 0.5) * 2.0) - float2(1.0));
    float2 average = fast::clamp((b - a) / w, float2(-1.0), float2(1.0));
    return 0.839999973773956298828125 - ((0.1599999964237213134765625 * average.x) * average.y);
}

static inline __attribute__((always_inline))
float3 shadeHit(thread const float3& origin, thread const float3& direction, thread const Hit& hit, thread const bool& shadows, constant HybridTraceParams& params, const device HybridIndices& indices, const device HybridVertices& vertices, const device HybridBVHNodes& nodes, const device HybridPrimitiveOrder& primitive_order, const device HybridTLASNodes& top_nodes, const device HybridInstanceOrder& instance_order, constant HybridInstances& scene_instances, const device HybridPrimitiveMaterials& primitive_materials)
{
    float3 p = origin + (direction * hit.t);
    float4 m = primitive_materials.data[hit.primitive];
    HybridInstanceData_1 instance;
    instance.world = scene_instances.entries[hit.instance_id].world;
    instance.inverse_world = scene_instances.entries[hit.instance_id].inverse_world;
    instance.tint = scene_instances.entries[hit.instance_id].tint;
    instance.material = scene_instances.entries[hit.instance_id].material;
    bool checker = m.w < 0.0;
    if (checker)
    {
        m.w = (-m.w) - 1.0;
    }
    float3 material = float3(mod(m.w, 256.0) / 255.0, floor(m.w / 256.0) / 255.0, float(checker));
    material = select(material, instance.material.xyz, instance.material.xyz >= float3(0.0));
    float4 _1018 = m;
    float3 _1020 = _1018.xyz * instance.tint.xyz;
    m.x = _1020.x;
    m.y = _1020.y;
    m.z = _1020.z;
    if (material.z > 0.5)
    {
        float2 param = p.xz;
        float2 param_1 = float2(((hit.t * 2.0) * params.sky_view.w) / float(params.sizes.y));
        float4 _1048 = m;
        float3 _1050 = _1048.xyz * checkerFactor(param, param_1);
        m.x = _1050.x;
        m.y = _1050.y;
        m.z = _1050.z;
    }
    float visibility = 1.0;
    bool _1076;
    if (shadows)
    {
        float3 param_2 = p + (hit.normal * 0.01200000010430812835693359375);
        float3 param_3 = fast::normalize(params.sun_direction.xyz);
        float param_4 = 100.0;
        _1076 = traceAny(param_2, param_3, param_4, params, indices, vertices, nodes, primitive_order, top_nodes, instance_order, scene_instances);
    }
    else
    {
        _1076 = shadows;
    }
    if (_1076)
    {
        visibility = 0.180000007152557373046875;
    }
    float3 param_5 = -direction;
    float3 param_6 = hit.normal;
    float3 param_7 = m.xyz;
    float param_8 = material.x;
    float param_9 = material.y;
    float param_10 = visibility;
    return directLight(param_5, param_6, param_7, param_8, param_9, param_10, params);
}

kernel void main0(constant HybridTraceParams& params [[buffer(0)]], const device HybridVertices& vertices [[buffer(1)]], const device HybridIndices& indices [[buffer(2)]], const device HybridBVHNodes& nodes [[buffer(3)]], const device HybridPrimitiveOrder& primitive_order [[buffer(4)]], device HybridRawOutput& raw_output [[buffer(5)]], const device HybridPrimitiveMaterials& primitive_materials [[buffer(10)]], const device HybridTLASNodes& top_nodes [[buffer(11)]], const device HybridInstanceOrder& instance_order [[buffer(12)]], constant HybridInstances& scene_instances [[buffer(13)]], texture2d<float> u_gbuffer_position [[texture(6)]], texture2d<float> u_gbuffer_normal [[texture(7)]], texture2d<float> u_gbuffer_albedo [[texture(8)]], texture2d<float> u_gbuffer_material [[texture(9)]], sampler u_gbuffer_positionSmplr [[sampler(6)]], sampler u_gbuffer_normalSmplr [[sampler(7)]], sampler u_gbuffer_albedoSmplr [[sampler(8)]], sampler u_gbuffer_materialSmplr [[sampler(9)]], uint3 gl_GlobalInvocationID [[thread_position_in_grid]], uint3 gl_WorkGroupID [[threadgroup_position_in_grid]], uint3 gl_LocalInvocationID [[thread_position_in_threadgroup]])
{
    uint x = gl_GlobalInvocationID.x;
    uint y = gl_GlobalInvocationID.y;
    if (params.camera_pos.w > 1.5)
    {
        uint slot = (params.sizes.x * params.sizes.y) + gl_WorkGroupID.x;
        uint2 p = uint2(raw_output.data[slot].xy) + gl_LocalInvocationID.xy;
        x = p.x;
        y = p.y;
    }
    uint width = params.sizes.x;
    uint height = params.sizes.y;
    if ((x >= width) || (y >= height))
    {
        return;
    }
    int2 pixel = int2(int(x), int(y));
    float4 albedo = u_gbuffer_albedo.read(uint2(pixel), 0);
    bool _1211 = albedo.w < 0.5;
    bool _1218;
    if (!_1211)
    {
        _1218 = params.sizes.z == 0u;
    }
    else
    {
        _1218 = _1211;
    }
    if (_1218)
    {
        uint2 param = uint2(x, y);
        uint2 param_1 = uint2(x, y);
        float3 param_2 = skyPixel(param, params);
        raw_output.data[(y * width) + x] = float4(traceDisplay(param_1, param_2, params), 1.0);
        return;
    }
    float3 p_1 = u_gbuffer_position.read(uint2(pixel), 0).xyz;
    float3 n = fast::normalize(u_gbuffer_normal.read(uint2(pixel), 0).xyz);
    float4 material = u_gbuffer_material.read(uint2(pixel), 0);
    uint param_3 = x;
    uint effects = effectMask(param_3, params);
    float3 sun = fast::normalize(params.sun_direction.xyz);
    float shadow = 1.0;
    bool _1276 = (effects & 1u) != 0u;
    bool _1289;
    if (_1276)
    {
        float3 param_4 = p_1 + (n * 0.00999999977648258209228515625);
        float3 param_5 = sun;
        float param_6 = 100.0;
        _1289 = traceAny(param_4, param_5, param_6, params, indices, vertices, nodes, primitive_order, top_nodes, instance_order, scene_instances);
    }
    else
    {
        _1289 = _1276;
    }
    if (_1289)
    {
        shadow = 0.180000007152557373046875;
    }
    float ao = 1.0;
    if ((effects & 2u) != 0u)
    {
        float3 _1304;
        if (abs(n.y) < 0.9900000095367431640625)
        {
            _1304 = cross(float3(0.0, 1.0, 0.0), n);
        }
        else
        {
            _1304 = float3(1.0, 0.0, 0.0);
        }
        float3 tangent = fast::normalize(_1304);
        float3 bitangent = cross(n, tangent);
        float visibility = 0.0;
        float2 param_7 = float2(float(x), float(y));
        float angle_offset = hash12(param_7) * 6.283185482025146484375;
        for (uint s = 0u; s < 6u; s++)
        {
            float angle = angle_offset + (float(s) * 2.399962902069091796875);
            float z = 0.25 + ((0.75 * float(s + 1u)) / 6.0);
            float radius = sqrt(fast::max(0.0, 1.0 - (z * z)));
            float3 dir = fast::normalize(((tangent * (cos(angle) * radius)) + (bitangent * (sin(angle) * radius))) + (n * z));
            float3 param_8 = p_1 + (n * 0.01200000010430812835693359375);
            float3 param_9 = dir;
            float param_10 = params.settings.x;
            if (!traceAny(param_8, param_9, param_10, params, indices, vertices, nodes, primitive_order, top_nodes, instance_order, scene_instances))
            {
                visibility += 1.0;
            }
        }
        ao = mix(0.5, 1.0, visibility / 6.0);
    }
    float3 param_11 = fast::normalize(params.camera_pos.xyz - p_1);
    float3 param_12 = n;
    float3 param_13 = albedo.xyz;
    float param_14 = material.x;
    float param_15 = material.y;
    float param_16 = shadow;
    float3 color = directLight(param_11, param_12, param_13, param_14, param_15, param_16, params) * ao;
    bool _1428 = (effects & 8u) != 0u;
    bool _1434;
    if (_1428)
    {
        _1434 = material.x < 1.0;
    }
    else
    {
        _1434 = _1428;
    }
    if (_1434)
    {
        float3 _1442;
        if (abs(n.y) < 0.9900000095367431640625)
        {
            _1442 = cross(float3(0.0, 1.0, 0.0), n);
        }
        else
        {
            _1442 = float3(1.0, 0.0, 0.0);
        }
        float3 tangent_1 = fast::normalize(_1442);
        float3 bitangent_1 = cross(n, tangent_1);
        float3 origin = p_1 + (n * 0.014999999664723873138427734375);
        float3 indirect = float3(0.0);
        float2 param_17 = float2(float(x), float(y));
        float phase = 6.283185482025146484375 * hash12(param_17);
        Hit param_21;
        for (uint i = 0u; i < 4u; i++)
        {
            float r = sqrt((float(i) + 0.5) / 4.0);
            float a = phase + (float(i) * 2.399962902069091796875);
            float3 dir_1 = ((tangent_1 * (r * cos(a))) + (bitangent_1 * (r * sin(a)))) + (n * sqrt(1.0 - (r * r)));
            float3 param_18 = origin;
            float3 param_19 = dir_1;
            float param_20 = 10.0;
            bool _1521 = traceClosest(param_18, param_19, param_20, param_21, params, indices, vertices, nodes, primitive_order, top_nodes, instance_order, scene_instances);
            Hit bounced = param_21;
            if (_1521)
            {
                float3 param_22 = origin;
                float3 param_23 = dir_1;
                Hit param_24 = bounced;
                bool param_25 = (effects & 1u) != 0u;
                indirect += shadeHit(param_22, param_23, param_24, param_25, params, indices, vertices, nodes, primitive_order, top_nodes, instance_order, scene_instances, primitive_materials);
            }
            else
            {
                float param_26 = dir_1.y;
                indirect += (sky(param_26) * 0.5);
            }
        }
        color += (((albedo.xyz * (1.0 - material.x)) * indirect) * 0.07500000298023223876953125);
    }
    bool _1562 = (effects & 4u) != 0u;
    bool _1569;
    if (_1562)
    {
        _1569 = material.x > 0.0500000007450580596923828125;
    }
    else
    {
        _1569 = _1562;
    }
    if (_1569)
    {
        float3 incoming = fast::normalize(p_1 - params.camera_pos.xyz);
        float3 reflected_dir = reflect(incoming, n);
        float param_27 = reflected_dir.y;
        float3 reflected_color = sky(param_27);
        float gloss = mix(48.0, 4.0, material.y);
        reflected_color += (float3(1.60000002384185791015625, 1.35000002384185791015625, 1.059999942779541015625) * powr(fast::max(dot(reflected_dir, float3(-0.739600241184234619140625, 0.647150218486785888671875, 0.18490006029605865478515625)), 0.0), gloss));
        reflected_color += (float3(0.63999998569488525390625, 0.819999992847442626953125, 1.25) * powr(fast::max(dot(reflected_dir, float3(0.717279374599456787109375, 0.327899158000946044921875, -0.614810883998870849609375)), 0.0), gloss));
        float3 param_28 = p_1 + (n * 0.014999999664723873138427734375);
        float3 param_29 = reflected_dir;
        float param_30 = 100.0;
        Hit param_31;
        bool _1634 = traceClosest(param_28, param_29, param_30, param_31, params, indices, vertices, nodes, primitive_order, top_nodes, instance_order, scene_instances);
        Hit reflected = param_31;
        if (_1634)
        {
            float3 param_32 = p_1 + (n * 0.014999999664723873138427734375);
            float3 param_33 = reflected_dir;
            Hit param_34 = reflected;
            bool param_35 = (effects & 1u) != 0u;
            reflected_color = shadeHit(param_32, param_33, param_34, param_35, params, indices, vertices, nodes, primitive_order, top_nodes, instance_order, scene_instances, primitive_materials);
        }
        color = mix(color, reflected_color * albedo.xyz, float3(fast::clamp(material.x * params.settings.y, 0.0, 0.85000002384185791015625)));
    }
    uint2 param_36 = uint2(x, y);
    float3 param_37 = fast::max(color, float3(0.0));
    raw_output.data[(y * width) + x] = float4(traceDisplay(param_36, param_37, params), 1.0);
}
