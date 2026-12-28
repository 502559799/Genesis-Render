// Additional dielectric and anisotropic lobes for Lit materials. The last
// two vectors are shared with the mutually exclusive Cloth and SSS models.
// extra.yzw = clearcoat / coat roughness / transmission
// color2    = IOR / brush strength / angle in radians / transmission thickness
vec3 gsBrushT = vec3(1.0, 0.0, 0.0);

vec3 gsTangent(vec3 N, vec4 tangent, float angle)
{
    vec3 t = tangent.xyz - N * dot(tangent.xyz, N);
    if (!(dot(t, t) > 1e-6))
        t = cross(abs(N.y) < 0.99 ? vec3(0,1,0) : vec3(1,0,0), N);
    t = normalize(t);
    vec3 b = cross(N, t) * (tangent.w < 0.0 ? -1.0 : 1.0);
    return t * cos(angle) + b * sin(angle);
}

#ifdef GS_PHYSICAL_MAPS
#include "common/physical_maps.h"
#endif

// Anisotropic GGX distribution times height-correlated Smith visibility.
// The glTF strength widens alpha along the rotated tangent only.
float gsAnisotropicDV(PbrSurface s, vec3 L, vec3 H, float nl, float nv, float nh, float strength)
{
    vec3 B = cross(s.N, gsBrushT);
    float a = s.roughness * s.roughness;
    vec2 axes = vec2(mix(a, 1.0, strength * strength), a);
    vec2 h = vec2(dot(H, gsBrushT), dot(H, B)) / axes;
    float norm = dot(h, h) + nh * nh;
    float D = 1.0 / max(GS_PI * axes.x * axes.y * norm * norm, 1e-8);
    vec2 v = axes * vec2(dot(s.V, gsBrushT), dot(s.V, B));
    vec2 l = axes * vec2(dot(L, gsBrushT), dot(L, B));
    return D * 0.5 / max(nl * length(vec3(v, nv)) + nv * length(vec3(l, nl)), 1e-5);
}

vec3 gsLayeredLight(PbrSurface s, vec3 L, vec3 radiance, vec4 ext, vec4 optical)
{
#ifdef GS_SURFACE_LAYER
    if (s.shading_mode > GS_SHADING_BLINN_PHONG)
        return gsEvaluateDirectLight(s, L, radiance, ext, optical);
#endif
    // With equal indices the base has no interface, even at grazing angles.
    bool matched = optical.x == 1.0 && s.metallic == 0.0;
#ifdef GS_PHYSICAL_MAPS
    ext = gsExt;
    optical = gsOptical;
#else
    if (s.shading_mode > GS_SHADING_BLINN_PHONG || (!matched && ext.y <= 0.0 && optical.y <= 0.0))
        return gsEvaluateDirectLight(s, L, radiance, ext, optical);
#endif
    float nl = dot(s.N, L);
    if (nl <= 0.0) return vec3(0.0);
    float nv = max(dot(s.N, s.V), 1e-5);
    vec3 H = normalize(s.V + L);
    float nh = max(dot(s.N, H), 0.0);
    float vh = max(dot(s.V, H), 0.0);
    vec3 base;
    if (matched)
        base = s.albedo * radiance * (nl / GS_PI);
    else if (optical.y > 0.0)
    {
        vec3 F = gsFresnelSchlick(vh, s.F0);
        vec3 diffuse = (vec3(1.0) - F) * (1.0 - s.metallic) * s.albedo / GS_PI;
        base = (diffuse + F * gsAnisotropicDV(s, L, H, nl, nv, nh, optical.y)) * radiance * nl;
    }
    else
        base = gsEvaluateDirectLight(s, L, radiance, ext, optical);
#ifdef GS_PHYSICAL_MAPS
    // Charlie distribution with the Neubelt visibility approximation.
    float strength = max(max(gsSheen.r, gsSheen.g), gsSheen.b);
    if (strength > 0.0)
    {
        float D = gsDistributionCharlie(nh, gsSheen.a);
        float visibility = 0.25 / max(nl + nv - nl * nv, 1e-4);
        float grazing = pow(1.0 - min(nl, nv), 5.0);
        base = base * (1.0 - strength * grazing) + gsSheen.rgb * radiance * (D * visibility * nl);
    }
    nl = max(dot(gsCoatN, L), 0.0);
    nv = max(dot(gsCoatN, s.V), 1e-5);
    nh = max(dot(gsCoatN, H), 0.0);
#endif
    if (ext.y <= 0.0) return base;
    float r = max(ext.z, GS_MIN_ROUGHNESS);
    float Fcoat = ext.y * gsFresnelSchlick(vh, vec3(0.04)).r;
    float coat = gsDistributionGGX(nh, r) * gsGeometrySmith(nv, nl, r) / max(4.0 * nv, 1e-5);
    return mix(base, radiance * coat, Fcoat);
}

#ifdef GS_TRANSMISSION
GS_TEX2D(1, 6, u_background);

vec3 gsRefractedColor(vec3 position, vec3 N, vec3 V, float ior, float roughness, float thickness)
{
    vec2 size = vec2(textureSize(u_background, 0));
    vec2 uv = gl_FragCoord.xy / size;
    if (thickness > 0.0)
    {
        vec3 ray = refract(-V, N, 1.0 / ior);
        vec4 start = u_view_projection * vec4(position, 1.0);
        vec4 endPos = u_view_projection * vec4(position + ray * thickness, 1.0);
        if (start.w > 1e-5 && endPos.w > 1e-5)
        {
            vec2 shift = (endPos.xy / endPos.w - start.xy / start.w) * 0.5 * u_viewport_params.xy / size;
            vec2 edge = min(uv + shift, 1.0 - uv - shift);
            uv += shift * smoothstep(0.0, 0.03, min(edge.x, edge.y));
        }
    }
    vec3 center = textureLod(u_background, uv, 0.0).rgb;
    // A bounded five-tap footprint avoids building a screen pyramid on mobile.
    float spread = roughness * roughness * clamp((ior - 1.0) * 2.0, 0.0, 1.0);
    if (spread < 0.01) return center;
    vec2 d = vec2(0.79, 0.37) * spread * 0.025 * size.y;
    vec2 a = d / size;
    vec2 b = vec2(-d.y, d.x) / size;
    return (center * 2.0 + textureLod(u_background, uv + a, 0.0).rgb
            + textureLod(u_background, uv - a, 0.0).rgb
            + textureLod(u_background, uv + b, 0.0).rgb
            + textureLod(u_background, uv - b, 0.0).rgb) / 6.0;
}
#endif
