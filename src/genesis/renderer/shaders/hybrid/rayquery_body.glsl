struct Hit
{
    float t;
    vec3 normal;
    vec3 bary;
    uint primitive;
    uint instance_id;
};

uint readIndex(uint index)
{
    if (params.sizes.w != 0u) return INDEX_WORD(index);
    uint packed_indices = INDEX_WORD(index >> 1u);
    return (index & 1u) != 0u ? (packed_indices >> 16u) : (packed_indices & 0xffffu);
}

vec3 vertexPosition(uint vertex)
{
    uint base = vertex * 22u;
    return vec3(VERTEX(base), VERTEX(base + 1u), VERTEX(base + 2u));
}

vec3 vertexNormal(uint vertex)
{
    uint base = vertex * 22u;
    return vec3(VERTEX(base + 3u), VERTEX(base + 4u), VERTEX(base + 5u));
}

#ifdef GENESIS_INLINE_QUERY
bool traceClosest(vec3 ro, vec3 rd, float t_max, out Hit hit)
{
    rayQueryEXT q;
    rayQueryInitializeEXT(q, scene_as, gl_RayFlagsOpaqueEXT, 255u, ro, 0.001, rd, t_max);
    while (rayQueryProceedEXT(q)) {}
    if (rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionTriangleEXT)
        return false;
    hit.t = rayQueryGetIntersectionTEXT(q, true);
    hit.primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, true));
    hit.instance_id = uint(rayQueryGetIntersectionInstanceIdEXT(q, true));
    vec2 uv = rayQueryGetIntersectionBarycentricsEXT(q, true);
    hit.bary = vec3(1.0 - uv.x - uv.y, uv);
    uint base = 3u * hit.primitive;
    hit.normal = normalize(vertexNormal(readIndex(base)) * hit.bary.x +
                           vertexNormal(readIndex(base + 1u)) * uv.x +
                           vertexNormal(readIndex(base + 2u)) * uv.y);
    hit.normal = normalize(transpose(mat3(scene_instances.entries[hit.instance_id].inverse_world)) * hit.normal);
    return true;
}

bool traceAny(vec3 ro, vec3 rd, float t_max)
{
    rayQueryEXT q;
    rayQueryInitializeEXT(q, scene_as, gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT,
                          255u, ro, 0.001, rd, t_max);
    while (rayQueryProceedEXT(q)) {}
    return rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionTriangleEXT;
}
#else
bool slabIntersect(vec3 ro, vec3 rd, vec3 bmin, vec3 bmax, float t_max)
{
    vec3 safe_dir = rd + vec3(equal(rd, vec3(0.0))) * 1e-8;
    vec3 inv_dir = 1.0 / safe_dir;
    vec3 a = (bmin - ro) * inv_dir;
    vec3 b = (bmax - ro) * inv_dir;
    vec3 lo = min(a, b);
    vec3 hi = max(a, b);
    float near_t = max(max(lo.x, lo.y), max(lo.z, 0.001));
    float far_t = min(min(hi.x, hi.y), min(hi.z, t_max));
    return near_t <= far_t;
}

bool triangleIntersect(vec3 ro, vec3 rd, uint primitive, inout Hit hit)
{
    uint base = primitive * 3u;
    uint ia = readIndex(base);
    uint ib = readIndex(base + 1u);
    uint ic = readIndex(base + 2u);
    vec3 a = vertexPosition(ia);
    vec3 b = vertexPosition(ib);
    vec3 c = vertexPosition(ic);
    vec3 e1 = b - a;
    vec3 e2 = c - a;
    vec3 p = cross(rd, e2);
    float det = dot(e1, p);
    if (abs(det) < 1e-8) return false;
    float inv_det = 1.0 / det;
    vec3 tv = ro - a;
    float u = dot(tv, p) * inv_det;
    if (u < 0.0 || u > 1.0) return false;
    vec3 q = cross(tv, e1);
    float v = dot(rd, q) * inv_det;
    if (v < 0.0 || u + v > 1.0) return false;
    float t = dot(e2, q) * inv_det;
    if (t <= 0.001 || t >= hit.t) return false;
    hit.t = t;
    hit.bary = vec3(1.0 - u - v, u, v);
    hit.normal = normalize(vertexNormal(ia) * hit.bary.x + vertexNormal(ib) * hit.bary.y +
                           vertexNormal(ic) * hit.bary.z);
    hit.primitive = primitive;
    return true;
}

bool traceBLAS(vec3 ro, vec3 rd, bool any_hit, inout Hit hit)
{
    // CPU construction/validation limits depth to 63. Transformed directions
    // stay unnormalized so t is comparable across non-uniformly scaled instances.
    uint stack[65];
    uint count = 1u;
    stack[0] = 0u;
    bool found = false;
    while (count != 0u)
    {
        BVHNode node = NODE(stack[--count]);
        if (!slabIntersect(ro, rd, node.bounds_min, node.bounds_max, hit.t)) continue;
        if (node.count != 0u)
        {
            for (uint i = 0u; i < node.count; ++i)
                if (triangleIntersect(ro, rd, PRIMITIVE(node.left_first + i), hit))
                {
                    if (any_hit) return true;
                    found = true;
                }
        }
        else
        {
            stack[count++] = node.left_first + 1u;
            stack[count++] = node.left_first;
        }
    }
    return found;
}

bool traverseScene(vec3 ro, vec3 rd, float t_max, bool any_hit, out Hit hit)
{
    hit.t = t_max;
    hit.primitive = 0xffffffffu;
    uint stack[65];
    uint count = 1u;
    stack[0] = 0u;
    while (count != 0u)
    {
        BVHNode node = TOP_NODE(stack[--count]);
        if (!slabIntersect(ro, rd, node.bounds_min, node.bounds_max, hit.t)) continue;
        if (node.count == 0u)
        {
            stack[count++] = node.left_first + 1u;
            stack[count++] = node.left_first;
            continue;
        }
        for (uint i = 0u; i < node.count; ++i)
        {
            uint index = INSTANCE_INDEX(node.left_first + i);
            mat4 inv = scene_instances.entries[index].inverse_world;
            if (traceBLAS((inv * vec4(ro, 1)).xyz, mat3(inv) * rd, any_hit, hit))
            {
                if (any_hit) return true;
                hit.instance_id = index;
                hit.normal = normalize(transpose(mat3(inv)) * hit.normal);
            }
        }
    }
    return hit.primitive != 0xffffffffu;
}

bool traceClosest(vec3 ro, vec3 rd, float t_max, out Hit hit)
{
    return traverseScene(ro, rd, t_max, false, hit);
}

bool traceAny(vec3 ro, vec3 rd, float t_max)
{
    Hit hit;
    return traverseScene(ro, rd, t_max, true, hit);
}
#endif

float hash12(vec2 p)
{
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

vec3 sky(float direction_y)
{
    vec3 horizon = vec3(0.41, 0.48, 0.55);
    return mix(horizon, vec3(0.055, 0.13, 0.28), smoothstep(-0.12, 0.60, direction_y));
}

vec3 directLight(vec3 view, vec3 n, vec3 albedo, float metallic, float roughness, float shadow)
{
    const vec3 sunlight = vec3(1.0, 0.93, 0.79);
    vec3 sun = normalize(params.sun_direction.xyz);
    float ndl = max(dot(n, sun), 0.0);
    float ndh = max(dot(n, normalize(sun + view)), 0.0);
    float gloss = mix(180.0, 7.0, roughness * roughness);
    vec3 f0 = mix(vec3(0.045), albedo, metallic);
    vec3 spec = f0 * pow(ndh, gloss) * mix(1.6, 0.35, roughness);
    return albedo * (vec3(0.105, 0.14, 0.20) + sunlight * ndl * shadow) * (1.0 - 0.65 * metallic)
         + sunlight * spec * shadow;
}

vec3 shadeHit(vec3 origin, vec3 direction, Hit hit, bool shadows)
{
    vec3 p = origin + direction * hit.t;
    vec4 m = MATERIAL(hit.primitive);
    HybridInstanceData instance = scene_instances.entries[hit.instance_id];
    bool checker = m.a < 0.0;
    if (checker) m.a = -m.a - 1.0;
    vec3 material = vec3(mod(m.a, 256.0) / 255.0, floor(m.a / 256.0) / 255.0, float(checker));
    material = mix(material, instance.material.xyz, greaterThanEqual(instance.material.xyz, vec3(0)));
    m.rgb *= instance.tint.rgb;
    if (material.z > 0.5) m.rgb *= checkerFactor(p.xz, vec2(hit.t * 2.0 * params.sky_view.w / float(params.sizes.y)));
    float visibility = 1.0;
    if (shadows && traceAny(p + hit.normal * 0.012, normalize(params.sun_direction.xyz), 100.0))
        visibility = 0.18;
    return directLight(-direction, hit.normal, m.rgb, material.x, material.y, visibility);
}

void main()
{
    uint x = PIXEL_X;
    uint y = PIXEL_Y;
    uint width = params.sizes.x;
    uint height = params.sizes.y;
    if (x >= width || y >= height) return;
    ivec2 pixel = ivec2(x, y);
    vec4 albedo = texelFetch(u_gbuffer_albedo, pixel, 0);
    vec2 uv = (vec2(x, y) + 0.5) / vec2(width, height);
    if (albedo.a < 0.5 || params.sizes.z == 0u)
    {
        vec2 ray_xy = (uv * 2.0 - 1.0) * params.sky_view.zw;
        float ray_y = (params.sky_view.x + params.sky_view.y * ray_xy.y) * inversesqrt(1.0 + dot(ray_xy, ray_xy));
        WRITE_COLOR(y * width + x, vec4(sky(ray_y), 1.0));
        return;
    }

    vec3 p = texelFetch(u_gbuffer_position, pixel, 0).xyz;
    vec3 n = normalize(texelFetch(u_gbuffer_normal, pixel, 0).xyz);
    vec4 material = texelFetch(u_gbuffer_material, pixel, 0);
    uint effects = uint(params.settings.z + 0.5);
    if (params.settings.w > 0.5 && x < width / 2u) effects = 0u;
    vec3 sun = normalize(params.sun_direction.xyz);
    float shadow = 1.0;
    if ((effects & 1u) != 0u && traceAny(p + n * 0.01, sun, 100.0)) shadow = 0.18;

    float ao = 1.0;
    if ((effects & 2u) != 0u)
    {
        vec3 tangent = normalize(abs(n.y) < 0.99 ? cross(vec3(0.0, 1.0, 0.0), n) : vec3(1.0, 0.0, 0.0));
        vec3 bitangent = cross(n, tangent);
        float visibility = 0.0;
        const uint sample_count = 6u;
        float angle_offset = hash12(vec2(x, y)) * 6.2831853;
        for (uint s = 0u; s < sample_count; ++s)
        {
            float angle = angle_offset + float(s) * 2.399963;
            float z = 0.25 + 0.75 * float(s + 1u) / float(sample_count);
            float radius = sqrt(max(0.0, 1.0 - z * z));
            vec3 dir = normalize(tangent * (cos(angle) * radius) + bitangent * (sin(angle) * radius) + n * z);
            if (!traceAny(p + n * 0.012, dir, params.settings.x)) visibility += 1.0;
        }
        ao = mix(0.5, 1.0, visibility / float(sample_count));
    }

    vec3 color = directLight(normalize(params.camera_pos.xyz - p), n, albedo.rgb, material.x, material.y, shadow) * ao;
    // Diffuse one-bounce radiance from nearby surfaces plus sky on a miss.
    if ((effects & 8u) != 0u && material.x < 1.0)
    {
        vec3 tangent = normalize(abs(n.y) < 0.99 ? cross(vec3(0,1,0), n) : vec3(1,0,0));
        vec3 bitangent = cross(n, tangent);
        vec3 origin = p + n * 0.015;
        vec3 indirect = vec3(0);
        float phase = 6.2831853 * hash12(vec2(x, y));
        for (uint i = 0u; i < 4u; ++i)
        {
            float r = sqrt((float(i) + 0.5) / 4.0);
            float a = phase + float(i) * 2.399963;
            vec3 dir = tangent * (r * cos(a)) + bitangent * (r * sin(a)) + n * sqrt(1.0-r*r);
            Hit bounced;
            if (traceClosest(origin, dir, 10.0, bounced))
                indirect += shadeHit(origin, dir, bounced, (effects & 1u) != 0u);
            else indirect += sky(dir.y) * 0.5;
        }
        color += albedo.rgb * (1.0 - material.x) * indirect * 0.075;
    }
    if ((effects & 4u) != 0u && material.x > 0.05)
    {
        vec3 incoming = normalize(p - params.camera_pos.xyz);
        vec3 reflected_dir = reflect(incoming, n);
        Hit reflected;
        vec3 reflected_color = sky(reflected_dir.y);
        // Broad studio lights are visible in the environment on ray misses.
        float gloss = mix(48.0, 4.0, material.y);
        reflected_color += vec3(1.6, 1.35, 1.06) * pow(max(dot(reflected_dir, normalize(vec3(-0.8, 0.7, 0.2))), 0.0), gloss);
        reflected_color += vec3(0.64, 0.82, 1.25) * pow(max(dot(reflected_dir, normalize(vec3(0.7, 0.32, -0.6))), 0.0), gloss);
        if (traceClosest(p + n * 0.015, reflected_dir, 100.0, reflected))
        {
            reflected_color = shadeHit(p + n * 0.015, reflected_dir, reflected, (effects & 1u) != 0u);
        }
        color = mix(color, reflected_color * albedo.rgb,
                    clamp(material.x * params.settings.y, 0.0, 0.85));
    }
    WRITE_COLOR(y * width + x, vec4(max(color, vec3(0.0)), 1.0));
}
