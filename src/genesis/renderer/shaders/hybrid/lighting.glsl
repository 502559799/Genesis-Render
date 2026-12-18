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

uint effectMask(uint x)
{
    if (params.settings.w > 0.5 && x < params.sizes.x / 2u) return 0u;
    return uint(params.settings.z + 0.5);
}

vec3 skyPixel(uvec2 p)
{
    vec2 uv = (vec2(p) + 0.5) / vec2(params.sizes.xy);
    vec2 ray_xy = (uv * 2.0 - 1.0) * params.sky_view.zw;
    float ray_y = (params.sky_view.x + params.sky_view.y * ray_xy.y) * inversesqrt(1.0 + dot(ray_xy, ray_xy));
    return sky(ray_y);
}
