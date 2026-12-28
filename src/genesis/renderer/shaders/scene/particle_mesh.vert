#include "common/genesis_shader.h"
#include "common/particle_mesh.h"

// 12 KiB fits the OpenGL 4.1 minimum uniform block size.
GS_UBO(1, 0, ParticleChunk) { vec4 u_particles[768]; };
void main()
{
    uint i = GS_INSTANCE_ID * 3u;
    meshVertex(u_particles[i], u_particles[i+1u], u_particles[i+2u].x);
}
