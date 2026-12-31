#pragma clang diagnostic ignored "-Wmissing-prototypes"

#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

struct SplatShBuffer
{
    float data[1];
};

struct SortPairs
{
    uint2 data[1];
};

struct GsplatProjParams
{
    float4x4 u_view_proj;
    float4x4 u_model;
    float4 u_cam_r0_fx;
    float4 u_cam_r1_fy;
    float4 u_cam_r2_cap;
    float4 u_cam_eye;
    float4 u_w0_limx;
    float4 u_w1_limy;
    float4 u_w2_scale2;
    float4 u_eye_local_eps2d;
    float4 u_clip_params;
    float4 u_viewport_op;
    float4 u_tint;
    uint4 u_counts;
};

struct SplatInputBuffer
{
    float4 data[1];
};

struct SplatProjectedBuffer
{
    float4 data[1];
};

constant uint3 gl_WorkGroupSize [[maybe_unused]] = uint3(256u, 1u, 1u);

static inline __attribute__((always_inline))
void writeCulled(thread const uint& dst, device SortPairs& pairs)
{
    pairs.data[dst] = uint2(4294967295u);
}

static inline __attribute__((always_inline))
float3 loadSh(thread const uint& base, thread const uint& idx, const device SplatShBuffer& sh_in)
{
    uint o = base + (idx * 3u);
    return float3(sh_in.data[o + 0u], sh_in.data[o + 1u], sh_in.data[o + 2u]);
}

static inline __attribute__((always_inline))
float3 evalSH(thread const float3& dc, thread const uint& sh_base, thread const uint& deg, thread const float3& dir, const device SplatShBuffer& sh_in)
{
    float3 c = dc;
    float x = dir.x;
    float y = dir.y;
    float z = dir.z;
    uint param = sh_base;
    uint param_1 = 0u;
    uint param_2 = sh_base;
    uint param_3 = 1u;
    uint param_4 = sh_base;
    uint param_5 = 2u;
    c += (((loadSh(param, param_1, sh_in) * ((-0.48860251903533935546875) * y)) + (loadSh(param_2, param_3, sh_in) * (0.48860251903533935546875 * z))) + (loadSh(param_4, param_5, sh_in) * ((-0.48860251903533935546875) * x)));
    if (deg >= 2u)
    {
        float xx = x * x;
        float yy = y * y;
        float zz = z * z;
        float xy = x * y;
        float yz = y * z;
        float xz = x * z;
        uint param_6 = sh_base;
        uint param_7 = 3u;
        uint param_8 = sh_base;
        uint param_9 = 4u;
        uint param_10 = sh_base;
        uint param_11 = 5u;
        uint param_12 = sh_base;
        uint param_13 = 6u;
        uint param_14 = sh_base;
        uint param_15 = 7u;
        c += (((((loadSh(param_6, param_7, sh_in) * (1.09254848957061767578125 * xy)) + (loadSh(param_8, param_9, sh_in) * ((-1.09254848957061767578125) * yz))) + (loadSh(param_10, param_11, sh_in) * (0.3153915703296661376953125 * (((2.0 * zz) - xx) - yy)))) + (loadSh(param_12, param_13, sh_in) * ((-1.09254848957061767578125) * xz))) + (loadSh(param_14, param_15, sh_in) * (0.546274244785308837890625 * (xx - yy))));
        if (deg >= 3u)
        {
            uint param_16 = sh_base;
            uint param_17 = 8u;
            uint param_18 = sh_base;
            uint param_19 = 9u;
            uint param_20 = sh_base;
            uint param_21 = 10u;
            uint param_22 = sh_base;
            uint param_23 = 11u;
            uint param_24 = sh_base;
            uint param_25 = 12u;
            uint param_26 = sh_base;
            uint param_27 = 13u;
            uint param_28 = sh_base;
            uint param_29 = 14u;
            float3 _326 = c + (((((((loadSh(param_16, param_17, sh_in) * (((-0.590043604373931884765625) * y) * ((3.0 * xx) - yy))) + (loadSh(param_18, param_19, sh_in) * ((2.8906114101409912109375 * xy) * z))) + (loadSh(param_20, param_21, sh_in) * (((-0.4570457935333251953125) * y) * (((4.0 * zz) - xx) - yy)))) + (loadSh(param_22, param_23, sh_in) * ((0.3731763362884521484375 * z) * (((2.0 * zz) - (3.0 * xx)) - (3.0 * yy))))) + (loadSh(param_24, param_25, sh_in) * (((-0.4570457935333251953125) * x) * (((4.0 * zz) - xx) - yy)))) + (loadSh(param_26, param_27, sh_in) * ((1.44530570507049560546875 * z) * (xx - yy)))) + (loadSh(param_28, param_29, sh_in) * (((-0.590043604373931884765625) * x) * (xx - (3.0 * yy)))));
            c = _326;
        }
    }
    return fast::max(c, float3(0.0));
}

static inline __attribute__((always_inline))
float3 gsSrgbToLinear(thread const float3& c)
{
    float3 lo = c / float3(12.9200000762939453125);
    float3 hi = powr((c + float3(0.054999999701976776123046875)) / float3(1.05499994754791259765625), float3(2.400000095367431640625));
    return select(hi, lo, c <= float3(0.040449999272823333740234375));
}

kernel void main0(const device SplatInputBuffer& splat_in [[buffer(0)]], const device SplatShBuffer& sh_in [[buffer(1)]], device SplatProjectedBuffer& proj_out [[buffer(2)]], device SortPairs& pairs [[buffer(3)]], constant GsplatProjParams& _356 [[buffer(4)]], uint3 gl_GlobalInvocationID [[thread_position_in_grid]])
{
    uint i = gl_GlobalInvocationID.x;
    uint limit = _356.u_counts.x;
    if (i >= limit)
    {
        return;
    }
    uint dst = _356.u_counts.y + i;
    uint flags = _356.u_counts.w;
    float4 v0 = splat_in.data[(i * 4u) + 0u];
    float4 v1 = splat_in.data[(i * 4u) + 1u];
    float4 v2 = splat_in.data[(i * 4u) + 2u];
    float4 v3 = splat_in.data[(i * 4u) + 3u];
    float alpha_cut = _356.u_clip_params.z;
    float op = fast::clamp((v0.w * _356.u_viewport_op.z) * _356.u_tint.w, 0.0, 1.0);
    if (fast::min(op, _356.u_cam_r2_cap.w) < alpha_cut)
    {
        uint param = dst;
        writeCulled(param, pairs);
        return;
    }
    float3 sp_pos = v0.xyz;
    float3 _444;
    if ((flags & 32u) != 0u)
    {
        _444 = (_356.u_model * float4(sp_pos, 1.0)).xyz;
    }
    else
    {
        _444 = sp_pos;
    }
    float3 p = _444;
    float3 rel = p - _356.u_cam_eye.xyz;
    float tz = dot(_356.u_cam_r2_cap.xyz, rel);
    bool _478 = tz <= _356.u_clip_params.x;
    bool _486;
    if (!_478)
    {
        _486 = tz >= _356.u_clip_params.y;
    }
    else
    {
        _486 = _478;
    }
    if (_486)
    {
        uint param_1 = dst;
        writeCulled(param_1, pairs);
        return;
    }
    float tx = dot(_356.u_cam_r0_fx.xyz, rel);
    float ty = dot(_356.u_cam_r1_fy.xyz, rel);
    float fx = _356.u_cam_r0_fx.w;
    float fy = _356.u_cam_r1_fy.w;
    bool ortho = (flags & 128u) != 0u;
    float _521;
    if (ortho)
    {
        _521 = 1.0;
    }
    else
    {
        _521 = 1.0 / tz;
    }
    float inv_tz = _521;
    float4 clip = _356.u_view_proj * float4(p, 1.0);
    if (clip.w <= 9.9999997473787516355514526367188e-06)
    {
        uint param_2 = dst;
        writeCulled(param_2, pairs);
        return;
    }
    float3 ndc = clip.xyz / float3(clip.w);
    float sx = ((ndc.x + 1.0) * 0.5) * _356.u_viewport_op.x;
    float sy = ((1.0 - ndc.y) * 0.5) * _356.u_viewport_op.y;
    float eps2d = _356.u_eye_local_eps2d.w;
    float a = eps2d;
    float b = 0.0;
    float c = eps2d;
    if ((flags & 1u) != 0u)
    {
        float lim_x = _356.u_w0_limx.w;
        float lim_y = _356.u_w1_limy.w;
        float tx_c = fast::clamp(tx * inv_tz, -lim_x, lim_x) * tz;
        float ty_c = fast::clamp(ty * inv_tz, -lim_y, lim_y) * tz;
        float j00 = fx * inv_tz;
        float _619;
        if (ortho)
        {
            _619 = 0.0;
        }
        else
        {
            _619 = (((-fx) * tx_c) * inv_tz) * inv_tz;
        }
        float j02 = _619;
        float j11 = fy * inv_tz;
        float _638;
        if (ortho)
        {
            _638 = 0.0;
        }
        else
        {
            _638 = (((-fy) * ty_c) * inv_tz) * inv_tz;
        }
        float j12 = _638;
        float3 t0 = (_356.u_w0_limx.xyz * j00) + (_356.u_w2_scale2.xyz * j02);
        float3 t1 = (_356.u_w1_limy.xyz * j11) + (_356.u_w2_scale2.xyz * j12);
        float scale2 = _356.u_w2_scale2.w;
        float s00 = v2.x * scale2;
        float s01 = v2.y * scale2;
        float s02 = v2.z * scale2;
        float s11 = v2.w * scale2;
        float s12 = v3.x * scale2;
        float s22 = v3.y * scale2;
        float3 u0 = float3(((s00 * t0.x) + (s01 * t0.y)) + (s02 * t0.z), ((s01 * t0.x) + (s11 * t0.y)) + (s12 * t0.z), ((s02 * t0.x) + (s12 * t0.y)) + (s22 * t0.z));
        float3 u1 = float3(((s00 * t1.x) + (s01 * t1.y)) + (s02 * t1.z), ((s01 * t1.x) + (s11 * t1.y)) + (s12 * t1.z), ((s02 * t1.x) + (s12 * t1.y)) + (s22 * t1.z));
        a = dot(t0, u0) + eps2d;
        b = dot(t0, u1);
        c = dot(t1, u1) + eps2d;
    }
    else
    {
        float ms = v3.z * _356.u_viewport_op.w;
        float r_px = (ms * fx) * inv_tz;
        a = (r_px * r_px) + eps2d;
        c = a;
        b = 0.0;
    }
    float det = (a * c) - (b * b);
    if (!(det > 9.9999999392252902907785028219223e-09))
    {
        uint param_3 = dst;
        writeCulled(param_3, pairs);
        return;
    }
    float mid = 0.5 * (a + c);
    float disc = sqrt(fast::max(0.0, (mid * mid) - det));
    float lambda1 = fast::max(0.100000001490116119384765625, mid + disc);
    float lambda2 = fast::max(0.100000001490116119384765625, mid - disc);
    float k = fast::min(3.3299999237060546875, sqrt(fast::max(0.0, 2.0 * log(op / alpha_cut))));
    if (k <= 0.001000000047497451305389404296875)
    {
        uint param_4 = dst;
        writeCulled(param_4, pairs);
        return;
    }
    float max_rad = _356.u_clip_params.w;
    float r1 = fast::min(max_rad, k * sqrt(lambda1));
    float r2 = fast::min(max_rad, k * sqrt(lambda2));
    bool _909 = r2 > 12.0;
    bool _916;
    if (_909)
    {
        _916 = k > _356.u_cam_eye.w;
    }
    else
    {
        _916 = _909;
    }
    if (_916)
    {
        float scale = fast::max(_356.u_cam_eye.w / k, 12.0 / r2);
        r1 *= scale;
        r2 *= scale;
        k *= scale;
        alpha_cut = fast::max(alpha_cut, op * exp(((-0.5) * k) * k));
    }
    float bound_r = fast::max(r1, r2);
    float width = _356.u_viewport_op.x;
    float height = _356.u_viewport_op.y;
    bool _958 = bound_r < 0.25;
    bool _966;
    if (!_958)
    {
        _966 = (sx + bound_r) < 0.0;
    }
    else
    {
        _966 = _958;
    }
    bool _975;
    if (!_966)
    {
        _975 = (sx - bound_r) > width;
    }
    else
    {
        _975 = _966;
    }
    bool _983;
    if (!_975)
    {
        _983 = (sy + bound_r) < 0.0;
    }
    else
    {
        _983 = _975;
    }
    bool _992;
    if (!_983)
    {
        _992 = (sy - bound_r) > height;
    }
    else
    {
        _992 = _983;
    }
    if (_992)
    {
        uint param_5 = dst;
        writeCulled(param_5, pairs);
        return;
    }
    float2 e1 = float2(1.0, 0.0);
    if (abs(b) > 9.9999999747524270787835121154785e-07)
    {
        float2 vv = float2(lambda1 - c, b);
        float len = length(vv);
        if (len > 9.9999999392252902907785028219223e-09)
        {
            e1 = vv / float2(len);
        }
    }
    else
    {
        if (c > a)
        {
            e1 = float2(0.0, 1.0);
        }
    }
    float2 e2 = float2(-e1.y, e1.x);
    if ((((sx < 0.0) || (sx > width)) || (sy < 0.0)) || (sy > height))
    {
        float2 extent = ((abs(e1) * r1) + (abs(e2) * r2)) + float2(0.5);
        bool _1071 = (sx + extent.x) < 0.0;
        bool _1081;
        if (!_1071)
        {
            _1081 = (sx - extent.x) > width;
        }
        else
        {
            _1081 = _1071;
        }
        bool _1090;
        if (!_1081)
        {
            _1090 = (sy + extent.y) < 0.0;
        }
        else
        {
            _1090 = _1081;
        }
        bool _1100;
        if (!_1090)
        {
            _1100 = (sy - extent.y) > height;
        }
        else
        {
            _1100 = _1090;
        }
        if (_1100)
        {
            uint param_6 = dst;
            writeCulled(param_6, pairs);
            return;
        }
    }
    float inv_w2 = 2.0 / width;
    float inv_h2 = 2.0 / height;
    if ((flags & 8u) == 0u)
    {
        ndc.z = 0.5;
    }
    float3 rgb = float3(1.0);
    if ((flags & 2u) != 0u)
    {
        if ((flags & 4u) != 0u)
        {
            uint sh_deg = _356.u_counts.z & 255u;
            uint sh_stride = _356.u_counts.z >> 8u;
            float3 vdir;
            if (ortho)
            {
                float3 _1148;
                if ((flags & 64u) != 0u)
                {
                    _1148 = _356.u_eye_local_eps2d.xyz;
                }
                else
                {
                    _1148 = _356.u_cam_r2_cap.xyz;
                }
                vdir = _1148;
            }
            else
            {
                float3 _1163;
                if ((flags & 64u) != 0u)
                {
                    _1163 = fast::normalize(sp_pos - _356.u_eye_local_eps2d.xyz);
                }
                else
                {
                    _1163 = fast::normalize(rel);
                }
                vdir = _1163;
            }
            float3 param_7 = v1.xyz;
            uint param_8 = i * sh_stride;
            uint param_9 = sh_deg;
            float3 param_10 = vdir;
            rgb = evalSH(param_7, param_8, param_9, param_10, sh_in);
        }
        else
        {
            rgb = v1.xyz;
        }
    }
    rgb = fast::clamp(rgb * _356.u_tint.xyz, float3(0.0), float3(1.0));
    if ((flags & 16u) != 0u)
    {
        float3 param_11 = rgb;
        rgb = gsSrgbToLinear(param_11);
    }
    float2 axis1 = float2((e1.x * r1) * inv_w2, (-(e1.y * r1)) * inv_h2);
    float2 axis2 = float2((e2.x * r2) * inv_w2, (-(e2.y * r2)) * inv_h2);
    proj_out.data[(dst * 4u) + 0u] = float4(ndc, k);
    proj_out.data[(dst * 4u) + 1u] = float4(axis1.x, axis1.y, axis2.x, axis2.y);
    proj_out.data[(dst * 4u) + 2u] = float4(rgb.x, rgb.y, rgb.z, op);
    proj_out.data[(dst * 4u) + 3u] = float4(alpha_cut, _356.u_cam_r2_cap.w, 0.0, 0.0);
    uint depth_key = ((~as_type<uint>(tz)) >> 7u) & 16777215u;
    if (depth_key == 16777215u)
    {
        depth_key = 16777214u;
    }
    pairs.data[dst] = uint2(depth_key, dst);
}
