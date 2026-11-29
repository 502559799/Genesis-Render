/*
 * Genesis Render - directional shadow map fragment shader.
 * Stores the non-linear window depth [0,1] in red; the alpha channel is 1 so
 * the target stays well-defined.  Alpha-tested materials could discard here
 * later using their material set; the depth pre-pass currently renders all
 * casters as solid (the engine's default materials are opaque).
 */
#include "common/genesis_shader.h"

GS_OUT(0, vec4, out_shadow_depth);

void main()
{
    out_shadow_depth = vec4(gl_FragCoord.z, 0.0, 0.0, 1.0);
}
