#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

struct RadixHistBuffer
{
    uint data[1];
};

struct PushConstants
{
    uint4 u_params;
};

struct VisibleRange
{
    uint4 range;
};

struct IndirectArgs
{
    uint4 commands[4];
};

constant uint3 gl_WorkGroupSize [[maybe_unused]] = uint3(1u);

kernel void main0(const device RadixHistBuffer& hist_in [[buffer(0)]], device VisibleRange& compact [[buffer(1)]], device IndirectArgs& args_out [[buffer(2)]], constant PushConstants& _18 [[buffer(24)]])
{
    uint count = hist_in.data[_18.u_params.x];
    uint tiles = max(1u, ((count + 255u) / 256u));
    uint blocks = ((tiles * 64u) + 511u) / 512u;
    uint top = (blocks + 511u) / 512u;
    compact.range = uint4(count, tiles, blocks, top);
    args_out.commands[0] = uint4(4u, count, 0u, 0u);
    args_out.commands[1] = uint4(tiles, 1u, 1u, 0u);
    args_out.commands[2] = uint4(blocks, 1u, 1u, 0u);
    args_out.commands[3] = uint4(top, 1u, 1u, 0u);
}
