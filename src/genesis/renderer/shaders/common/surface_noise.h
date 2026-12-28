// One object-space field drives both visible fragments and shadow casters.
#ifdef GS_SHADOW_LAYER
GS_UBO(0, 0, SurfaceFx)
#elif defined(GS_SURFACE_LAYER)
GS_UBO(2, 1, SurfaceFx)
#else
GS_UBO(0, 3, SurfaceFx)
#endif
{
    vec4 u_fx;         // distortion, dissolve, fresnel strength, depth fade
    vec4 u_shape;      // noise scale, flow speed, edge width, fresnel exponent
    vec4 u_edge;       // HDR dissolve and rim tint
    vec4 u_depth_coeff;
    vec4 u_target;     // inverse width, inverse height, height / width, seconds
};

// Integer hashing avoids sin-based noise diverging between shader compilers.
float gsFxCell(ivec3 p)
{
    uvec3 q = uvec3(p);
    uint h = q.x * 1597334677u ^ q.y * 3812015801u ^ q.z * 2798796415u;
    h = (h ^ (h >> 16u)) * 2246822519u;
    return float((h ^ (h >> 13u)) & 65535u) / 65535.0;
}

float gsFxNoise(vec3 p)
{
    ivec3 i = ivec3(floor(p));
    vec3 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = mix(gsFxCell(i), gsFxCell(i + ivec3(1,0,0)), f.x);
    float b = mix(gsFxCell(i + ivec3(0,1,0)), gsFxCell(i + ivec3(1,1,0)), f.x);
    float c = mix(gsFxCell(i + ivec3(0,0,1)), gsFxCell(i + ivec3(1,0,1)), f.x);
    float d = mix(gsFxCell(i + ivec3(0,1,1)), gsFxCell(i + ivec3(1,1,1)), f.x);
    return mix(mix(a, b, f.y), mix(c, d, f.y), f.z);
}

vec3 gsFxPosition(vec3 localPos)
{
    return localPos * u_shape.x + vec3(0.37, -1.0, 0.29) * (u_target.w * u_shape.y);
}

float gsFxEdge(float field)
{
    float delta = field - u_fx.y;
    if (delta < 0.0 || u_fx.y >= 1.0) discard;
    return u_shape.z > 0.0 ? 1.0 - smoothstep(0.0, u_shape.z, delta) : 0.0;
}
