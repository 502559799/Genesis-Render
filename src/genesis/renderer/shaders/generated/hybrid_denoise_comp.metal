#pragma clang diagnostic ignored "-Wmissing-prototypes"

#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

struct HybridDenoiseParams
{
    uint4 sizes;
    float4 settings;
};

struct HybridDenoiseInput
{
    float4 data[1];
};

struct HybridDenoiseOutput
{
    uint data[1];
};

constant uint3 gl_WorkGroupSize [[maybe_unused]] = uint3(8u, 8u, 1u);

static inline __attribute__((always_inline))
uint packRGBA(thread float3& color)
{
    color /= (float3(1.0) + color);
    color = powr(fast::max(color, float3(0.0)), float3(0.4545454680919647216796875));
    uint3 c = uint3((fast::clamp(color, float3(0.0), float3(1.0)) * 255.0) + float3(0.5));
    return ((c.x | (c.y << 8u)) | (c.z << 16u)) | 4278190080u;
}

kernel void main0(constant HybridDenoiseParams& params [[buffer(0)]], const device HybridDenoiseInput& input_image [[buffer(1)]], device HybridDenoiseOutput& output_image [[buffer(2)]], texture2d<float> u_denoise_position [[texture(11)]], texture2d<float> u_denoise_normal [[texture(12)]], sampler u_denoise_positionSmplr [[sampler(11)]], sampler u_denoise_normalSmplr [[sampler(12)]], uint3 gl_GlobalInvocationID [[thread_position_in_grid]])
{
    uint x = gl_GlobalInvocationID.x;
    uint y = gl_GlobalInvocationID.y;
    uint width = params.sizes.x;
    uint height = params.sizes.y;
    if ((x >= width) || (y >= height))
    {
        return;
    }
    uint index = (y * width) + x;
    float3 center_position = u_denoise_position.read(uint2(int2(int(x), int(y))), 0).xyz;
    float3 center_normal = u_denoise_normal.read(uint2(int2(int(x), int(y))), 0).xyz;
    float4 center = input_image.data[index];
    int radius = int(params.settings.x + 0.5);
    bool _143 = radius <= 0;
    bool _151;
    if (!_143)
    {
        _151 = dot(center_normal, center_normal) < 0.5;
    }
    else
    {
        _151 = _143;
    }
    if (_151)
    {
        float3 param = center.xyz;
        uint _162 = packRGBA(param);
        output_image.data[index] = _162;
        return;
    }
    float4 sum = float4(0.0);
    float weight_sum = 0.0;
    for (int dy = -2; dy <= 2; dy++)
    {
        for (int dx = -2; dx <= 2; dx++)
        {
            bool _191 = abs(dx) > radius;
            bool _199;
            if (!_191)
            {
                _199 = abs(dy) > radius;
            }
            else
            {
                _199 = _191;
            }
            if (_199)
            {
                continue;
            }
            int2 p = int2(int(x) + dx, int(y) + dy);
            bool _216 = p.x < 0;
            bool _223;
            if (!_216)
            {
                _223 = p.y < 0;
            }
            else
            {
                _223 = _216;
            }
            bool _232;
            if (!_223)
            {
                _232 = p.x >= int(width);
            }
            else
            {
                _232 = _223;
            }
            bool _241;
            if (!_232)
            {
                _241 = p.y >= int(height);
            }
            else
            {
                _241 = _232;
            }
            if (_241)
            {
                continue;
            }
            uint sample_index = (uint(p.y) * width) + uint(p.x);
            float3 sample_position = u_denoise_position.read(uint2(p), 0).xyz;
            float3 sample_normal = u_denoise_normal.read(uint2(p), 0).xyz;
            float spatial = exp((-float((dx * dx) + (dy * dy))) * 0.3499999940395355224609375);
            float position_weight = exp((-length(sample_position - center_position)) * params.settings.y);
            float normal_weight = powr(fast::max(dot(sample_normal, center_normal), 0.0), params.settings.z);
            float weight = (spatial * position_weight) * normal_weight;
            sum += (input_image.data[sample_index] * weight);
            weight_sum += weight;
        }
    }
    float3 _321;
    if (weight_sum > 0.0)
    {
        _321 = sum.xyz / float3(weight_sum);
    }
    else
    {
        _321 = center.xyz;
    }
    float3 param_1 = _321;
    uint _334 = packRGBA(param_1);
    output_image.data[index] = _334;
}
