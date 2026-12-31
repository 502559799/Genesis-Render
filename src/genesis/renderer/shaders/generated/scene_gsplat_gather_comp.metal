#pragma clang diagnostic ignored "-Wmissing-prototypes"
#pragma clang diagnostic ignored "-Wmissing-braces"
#pragma clang diagnostic ignored "-Wunused-variable"

#include <metal_stdlib>
#include <simd/simd.h>
#include <metal_atomic>

using namespace metal;

template<typename T, size_t Num>
struct spvUnsafeArray
{
    T elements[Num ? Num : 1];

    thread T& operator [] (size_t pos) thread
    {
        return elements[pos];
    }
    constexpr const thread T& operator [] (size_t pos) const thread
    {
        return elements[pos];
    }

    device T& operator [] (size_t pos) device
    {
        return elements[pos];
    }
    constexpr const device T& operator [] (size_t pos) const device
    {
        return elements[pos];
    }

    constexpr const constant T& operator [] (size_t pos) const constant
    {
        return elements[pos];
    }

    threadgroup T& operator [] (size_t pos) threadgroup
    {
        return elements[pos];
    }
    constexpr const threadgroup T& operator [] (size_t pos) const threadgroup
    {
        return elements[pos];
    }
};

struct PushConstants
{
    uint4 u_params;
};

struct VisibleRange
{
    uint4 range;
};

struct SortPairsIn
{
    uint2 data[1];
};

struct RadixHistBuffer
{
    uint data[1];
};

struct SplatInstanceBuffer
{
    float4 data[1];
};

struct SplatProjectedBuffer
{
    float4 data[1];
};

constant uint3 gl_WorkGroupSize [[maybe_unused]] = uint3(256u, 1u, 1u);

kernel void main0(const device SortPairsIn& pairs_in [[buffer(0)]], const device RadixHistBuffer& hist_in [[buffer(1)]], device SplatInstanceBuffer& instances [[buffer(2)]], const device VisibleRange& compact [[buffer(3)]], const device SplatProjectedBuffer& proj_in [[buffer(4)]], constant PushConstants& _51 [[buffer(24)]], uint3 gl_LocalInvocationID [[thread_position_in_threadgroup]], uint3 gl_WorkGroupID [[threadgroup_position_in_grid]])
{
    threadgroup spvUnsafeArray<uint, 512> members;
    uint lane = gl_LocalInvocationID.x;
    uint tile = gl_WorkGroupID.x;
    uint index = (tile * 256u) + lane;
    for (uint i = lane; i < 512u; i += 256u)
    {
        members[i] = 0u;
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    uint _58;
    if (_51.u_params.x != 0u)
    {
        _58 = _51.u_params.x;
    }
    else
    {
        _58 = ((device uint*)&compact.range)[0u];
    }
    uint count = _58;
    uint _75;
    if (_51.u_params.x != 0u)
    {
        _75 = _51.u_params.z;
    }
    else
    {
        _75 = ((device uint*)&compact.range)[1u];
    }
    uint tiles = _75;
    uint2 _91;
    if (index < count)
    {
        _91 = pairs_in.data[index];
    }
    else
    {
        _91 = uint2(4294967295u);
    }
    uint2 pair = _91;
    bool valid = pair.x != 4294967295u;
    uint digit = (pair.x >> _51.u_params.y) & _51.u_params.w;
    uint base = digit * 8u;
    uint word = lane >> 5u;
    uint bit = 1u << (lane & 31u);
    if (valid)
    {
        uint _142 = atomic_fetch_or_explicit((threadgroup atomic_uint*)&members[base + word], bit, memory_order_relaxed);
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (!valid)
    {
        return;
    }
    uint rank = uint(int(popcount(members[base + word] & (bit - 1u))));
    for (uint w = 0u; w < word; w++)
    {
        rank += uint(int(popcount(members[base + w])));
    }
    uint dst = hist_in.data[(digit * tiles) + tile] + rank;
    for (uint j = 0u; j < 4u; j++)
    {
        instances.data[(4u * dst) + j] = proj_in.data[(4u * pair.y) + j];
    }
}
