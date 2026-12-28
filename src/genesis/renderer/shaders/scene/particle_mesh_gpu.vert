#define GS_REQUIRES_GL430 1
#include "common/genesis_shader.h"
#include "common/particle_mesh.h"

// Same 80-byte stride as the compacted output of particle_sim.comp.
struct LiveParticle
{
    vec4 position_size;
    vec4 velocity_life;
    vec4 color;
    vec4 spin;
    uvec4 ticks;
};
GS_SSBO_RO(1, 0, ParticleInstances) { LiveParticle data[]; } live;
void main()
{
    LiveParticle p = live.data[GS_INSTANCE_ID];
    meshVertex(p.position_size, p.color, p.spin.x);
}
