// Stable 6-bit radix scatter. Each digit owns a 256-bit membership mask.
// Prefix popcounts count only earlier input lanes, independent of the order
// in which atomics run. No subgroup size assumption or local reordering.
#include "common/genesis_shader.h"
layout(local_size_x = 256) in;

GS_SSBO_RO(0, 0, SortPairsIn) { uvec2 data[]; } pairs_in;
GS_SSBO_RO(0, 1, RadixHistBuffer) { uint data[]; } hist_in;
#ifdef GS_FINAL_SCATTER
GS_SSBO_WO(0, 2, SplatInstanceBuffer) { vec4 data[]; } instances;
GS_SSBO_RO(0, 4, SplatProjectedBuffer) { vec4 data[]; } proj_in;
#else
GS_SSBO_WO(0, 2, SortPairsOut) { uvec2 data[]; } pairs_out;
#endif
GS_SSBO_RO(0, 3, VisibleRange) { uvec4 range; } compact;

GS_PUSH(PushConstants)
{
    uvec4 u_params; // input count (0 = compacted), shift, input tiles, digit mask
};

shared uint members[64 * 8];

void main()
{
    uint lane = gl_LocalInvocationID.x;
    uint tile = gl_WorkGroupID.x;
    uint index = tile * 256u + lane;
    for (uint i = lane; i < 512u; i += 256u) members[i] = 0u;
    barrier();

    uint count = u_params.x != 0u ? u_params.x : compact.range.x;
    uint tiles = u_params.x != 0u ? u_params.z : compact.range.y;
    uvec2 pair = index < count ? pairs_in.data[index] : uvec2(0xFFFFFFFFu);
    bool valid = pair.x != 0xFFFFFFFFu;
    uint digit = (pair.x >> u_params.y) & u_params.w;
    uint base = digit * 8u;
    uint word = lane >> 5u;
    uint bit = 1u << (lane & 31u);
    if (valid) atomicOr(members[base + word], bit);
    barrier();
    if (!valid) return;

    uint rank = uint(bitCount(members[base + word] & (bit - 1u)));
    for (uint w = 0u; w < word; ++w)
        rank += uint(bitCount(members[base + w]));
    uint dst = hist_in.data[digit * tiles + tile] + rank;
#ifdef GS_FINAL_SCATTER
    // The last scatter writes the draw layout directly. No extra pass over the sorted pairs.
    for (uint j = 0u; j < 4u; ++j)
        instances.data[4u * dst + j] = proj_in.data[4u * pair.y + j];
#else
    pairs_out.data[dst] = pair;
#endif
}
