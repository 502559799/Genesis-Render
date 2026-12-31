#pragma clang diagnostic ignored "-Wmissing-prototypes"
#pragma clang diagnostic ignored "-Wmissing-braces"

#include <metal_stdlib>
#include <simd/simd.h>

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

struct ScanBlockSumBuffer
{
    uint data[1];
};

struct ScanDataBuffer
{
    uint data[1];
};

constant uint3 gl_WorkGroupSize [[maybe_unused]] = uint3(256u, 1u, 1u);

kernel void main0(device ScanDataBuffer& scan_data [[buffer(0)]], device ScanBlockSumBuffer& block_sums [[buffer(1)]], const device VisibleRange& compact [[buffer(2)]], constant PushConstants& _28 [[buffer(24)]], uint3 gl_LocalInvocationID [[thread_position_in_threadgroup]], uint3 gl_WorkGroupID [[threadgroup_position_in_grid]])
{
    threadgroup spvUnsafeArray<uint, 512> s_buf;
    uint tid = gl_LocalInvocationID.x;
    uint wg = gl_WorkGroupID.x;
    uint base = wg * 512u;
    uint count = _28.u_params.x;
    if (count == 0u)
    {
        uint _43;
        if (_28.u_params.z == 0u)
        {
            _43 = 64u * ((device uint*)&compact.range)[1u];
        }
        else
        {
            uint _59;
            if (_28.u_params.z == 1u)
            {
                _59 = ((device uint*)&compact.range)[2u];
            }
            else
            {
                _59 = ((device uint*)&compact.range)[3u];
            }
            _43 = _59;
        }
        count = _43;
    }
    uint mode = _28.u_params.y;
    if (mode == 2u)
    {
        uint add_val = block_sums.data[wg];
        if ((base + tid) < count)
        {
            uint _98 = base + tid;
            scan_data.data[_98] += add_val;
        }
        if (((base + tid) + 256u) < count)
        {
            uint _116 = (base + tid) + 256u;
            scan_data.data[_116] += add_val;
        }
        return;
    }
    uint _132;
    if ((base + tid) < count)
    {
        _132 = scan_data.data[base + tid];
    }
    else
    {
        _132 = 0u;
    }
    s_buf[tid] = _132;
    uint _152;
    if (((base + tid) + 256u) < count)
    {
        _152 = scan_data.data[(base + tid) + 256u];
    }
    else
    {
        _152 = 0u;
    }
    s_buf[tid + 256u] = _152;
    uint offset = 1u;
    for (uint d = 256u; d > 0u; d = d >> 1u)
    {
        threadgroup_barrier(mem_flags::mem_threadgroup);
        if (tid < d)
        {
            uint ai = (offset * ((2u * tid) + 1u)) - 1u;
            uint bi = (offset * ((2u * tid) + 2u)) - 1u;
            s_buf[bi] += s_buf[ai];
        }
        offset = offset << 1u;
    }
    if (tid == 0u)
    {
        if (mode == 1u)
        {
            block_sums.data[wg] = s_buf[511];
        }
        s_buf[511] = 0u;
    }
    for (uint d_1 = 1u; d_1 < 512u; d_1 = d_1 << 1u)
    {
        offset = offset >> 1u;
        threadgroup_barrier(mem_flags::mem_threadgroup);
        if (tid < d_1)
        {
            uint ai_1 = (offset * ((2u * tid) + 1u)) - 1u;
            uint bi_1 = (offset * ((2u * tid) + 2u)) - 1u;
            uint tmp = s_buf[ai_1];
            s_buf[ai_1] = s_buf[bi_1];
            s_buf[bi_1] += tmp;
        }
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if ((base + tid) < count)
    {
        scan_data.data[base + tid] = s_buf[tid];
    }
    if (((base + tid) + 256u) < count)
    {
        scan_data.data[(base + tid) + 256u] = s_buf[tid + 256u];
    }
}
