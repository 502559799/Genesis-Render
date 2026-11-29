/*
 * FrameGraph Bloom stage 1: soft-knee HDR bright-pass / downsample filter.
 * Runs at half resolution when bound to a half-size target and the fullscreen
 * triangle generates one fragment per destination texel.
 */
#include "common/genesis_shader.h"
#include "common/fg_params.h"

GS_IN(0, vec2, v_uv);
GS_OUT(0, vec4, out_color);
GS_TEX2D(0, 1, u_fg_texture);

void main()
{
    vec3 color = texture(u_fg_texture, v_uv).rgb;
    float luminance = dot(color, vec3(0.2126, 0.7152, 0.0722));
    float threshold = u_fg1.z;
    float knee = max(u_fg4.z, 1e-3);
    // Quadratic soft knee around the threshold (Unreal/Filament style).
    float soft = clamp(luminance - threshold + knee, 0.0, 2.0 * knee);
    soft = soft * soft / (4.0 * knee + 1e-4);
    float contribution = max(soft, luminance - threshold) / max(luminance, 1e-4);
    // A mild 2x2-ish energy preservation is handled by bilinear downsampling;
    // clamp contribution so dark pixels stay black.
    contribution = clamp(contribution, 0.0, 8.0);
    out_color = vec4(color * contribution, 1.0);
}
