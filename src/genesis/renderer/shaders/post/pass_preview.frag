// Display conversion for the pass inspector. Source attachments remain untouched.
#include "common/genesis_shader.h"
#include "common/fg_params.h"

GS_IN(0, vec2, v_uv);
GS_OUT(0, vec4, out_color);
GS_TEX2D(0, 1, u_fg_texture);

void main()
{
    vec2 uv = vec2(v_uv.x, u_fg3.y > 0.5 ? 1.0 - v_uv.y : v_uv.y);
    vec4 sample_value = textureLod(u_fg_texture, uv, 0.0);
    vec3 c = sample_value.rgb;
    if (u_fg1.x == 1.0) {
        float ndc = u_fg3.w > 0.5 ? c.r : 2.0 * c.r - 1.0;
        vec4 view = u_fg_inv_proj * vec4(uv * 2.0 - 1.0, ndc, 1.0);
        c = vec3(clamp((-view.z / view.w - u_fg0.z) / max(u_fg0.w - u_fg0.z, 1e-5), 0.0, 1.0));
    } else if (u_fg1.x == 2.0) {
        c = vec3(c.r);
    } else if (u_fg1.x == 3.0) {
        c = max(c * u_fg2.z, vec3(0.0));
        c = pow(c / (1.0 + c), vec3(1.0 / 2.2));
    } else if (u_fg1.x == 6.0) {
        // The graph already tone mapped this attachment. Mirror the output
        // gamma without re-applying exposure or compressing highlights.
        c = u_fg3.x > 0.5 ? gsLinearToSrgb(c) : pow(max(c, vec3(0.0)), vec3(1.0 / max(u_fg2.w, 0.1)));
    } else if (u_fg1.x == 4.0 || u_fg1.x == 5.0) {
        // Keep negative normal/position components visible. The GBuffer
        // marks background pixels with zero alpha.
        if (u_fg1.x == 5.0) c /= 1.0 + abs(c);
        c = (0.5 + 0.5 * c) * sample_value.a;
    }
    out_color = vec4(c, 1.0);
}
