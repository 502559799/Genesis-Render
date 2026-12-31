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

constant uint3 gl_WorkGroupSize [[maybe_unused]] = uint3(256u, 1u, 1u);

kernel void main0(const device SortPairsIn& pairs_in [[buffer(0)]], device RadixHistBuffer& hist_out [[buffer(1)]], const device VisibleRange& compact [[buffer(2)]], constant PushConstants& _44 [[buffer(24)]], uint3 gl_LocalInvocationID [[thread_position_in_threadgroup]], uint3 gl_WorkGroupID [[threadgroup_position_in_grid]])
{
    threadgroup spvUnsafeArray<uint, 64> s_hist;
    uint tid = gl_LocalInvocationID.x;
    uint tile_id = gl_WorkGroupID.x;
    if (tid < 64u)
    {
        s_hist[tid] = 0u;
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    uint idx = (tile_id * 256u) + tid;
    uint _51;
    if (_44.u_params.x != 0u)
    {
        _51 = _44.u_params.x;
    }
    else
    {
        _51 = ((device uint*)&compact.range)[0u];
    }
    uint count = _51;
    uint _68;
    if (_44.u_params.x != 0u)
    {
        _68 = _44.u_params.z;
    }
    else
    {
        _68 = ((device uint*)&compact.range)[1u];
    }
    uint tiles = _68;
    if (idx < count)
    {
        uint key = ((device uint*)&pairs_in.data[idx])[0u];
        if (key != 4294967295u)
        {
            uint _106 = atomic_fetch_add_explicit((threadgroup atomic_uint*)&s_hist[(key >> _44.u_params.y) & _44.u_params.w], 1u, memory_order_relaxed);
        }
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (tid < 64u)
    {
        hist_out.data[(tid * tiles) + tile_id] = s_hist[tid];
    }
    bool _125 = idx == 0u;
    bool _131;
    if (_125)
    {
        _131 = _44.u_params.x != 0u;
    }
    else
    {
        _131 = _125;
    }
    if (_131)
    {
        hist_out.data[64u * tiles] = 0u;
    }
}
