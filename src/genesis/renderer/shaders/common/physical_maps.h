// The scene has buffers at bindings 0..2, so their corresponding Metal
// texture/sampler indices can be used by the extra material textures.
GS_TEX2D(1, 7, u_surface_map);
#ifdef GENESIS_MSL
#define GS_MATERIAL_TEX(b, name) GS_TEX2D(0, (b) - 8, name)
#else
#define GS_MATERIAL_TEX(b, name) GS_TEX2D(1, b, name)
#endif
GS_MATERIAL_TEX(8, u_sheen_map);
GS_MATERIAL_TEX(9, u_coat_normal);
GS_MATERIAL_TEX(10, u_anisotropy_map);

vec4 gsExt;
vec4 gsOptical;
vec4 gsSheen;
vec3 gsCoatN;

void gsGatherPhysical(vec3 N, vec3 V)
{
    int flags = int(u_map_params.x);
    int uv = int(u_map_params.y);
    gsExt = u_material_extra;
    gsOptical = u_material_color2;
    gsSheen = u_sheen;
    gsCoatN = N;
    if ((flags & 1) != 0)
    {
        vec4 mask = texture(u_surface_map, (uv & 15) == 15 ? v_uv1 : v_uv0);
        if ((uv & 15) != 0 && (uv & 15) != 15)
        {
            vec4 other = texture(u_surface_map, v_uv1);
            mask = mix(mask, other, notEqual(ivec4(uv) & ivec4(1, 2, 4, 8), ivec4(0)));
        }
        gsExt.yzw *= mask.rgb;
        gsOptical.w *= mask.a;
    }
    if ((flags & 2) != 0)
    {
        vec4 mask = texture(u_sheen_map, (uv & 16) != 0 ? v_uv1 : v_uv0);
        if (((uv >> 4) & 1) != ((uv >> 5) & 1))
            mask.a = texture(u_sheen_map, (uv & 32) != 0 ? v_uv1 : v_uv0).a;
        gsSheen *= mask;
    }
    if ((flags & 4) != 0)
    {
        vec3 n = normalize(v_normal);
        vec3 t = gsTangent(n, v_tangent, 0.0);
        vec3 b = cross(n, t) * v_tangent.w;
        vec3 map = 2.0 * texture(u_coat_normal, (uv & 64) != 0 ? v_uv1 : v_uv0).xyz - 1.0;
        map.xy *= u_map_params.z;
        gsCoatN = normalize(mat3(t, b, n) * map);
        if (u_material_params1.z > 0.5 && dot(gsCoatN, V) < 0.0) gsCoatN = -gsCoatN;
    }
    if ((flags & 8) != 0)
    {
        vec3 map = texture(u_anisotropy_map, (uv & 128) != 0 ? v_uv1 : v_uv0).rgb;
        vec2 direction = 2.0 * map.xy - 1.0;
        gsOptical.y *= map.b;
        if (dot(direction, direction) > 1e-4) gsOptical.z += atan(direction.y, direction.x);
    }
}
