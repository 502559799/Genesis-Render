// Shared with the TAA resource layout. The history slot is unused.
GS_IN(0, vec2, v_uv);
GS_OUT(0, vec4, out_color);
GS_TEX2D(0, 1, u_hdr_color);
GS_TEX2D(0, 3, u_scene_depth);

vec3 viewPosition(vec2 uv)
{
    float d = textureLod(u_scene_depth, uv, 0.0).r;
    float z = u_fg3.w > 0.5 ? d : 2.0 * d - 1.0;
    vec4 p = u_fg_inv_proj * vec4(uv * 2.0 - 1.0, z, 1.0);
    return p.xyz / max(p.w, 1e-6);
}
