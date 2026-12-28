#include "common/genesis_shader.h"
#define GS_SHADOW_LAYER
#include "common/surface_noise.h"

GS_IN(0, vec3, v_local);
GS_OUT(0, vec4, out_shadow_depth);

void main()
{
    if (u_fx.y > 0.0) gsFxEdge(gsFxNoise(gsFxPosition(v_local)));
    out_shadow_depth = vec4(gl_FragCoord.z, 0.0, 0.0, 1.0);
}
