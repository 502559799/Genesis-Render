/*
 * Genesis Render - TFLite subset kernels.
 *
 * Design notes
 * ------------
 * * Everything is NHWC float32.  DEQUANTIZE of the float16 model weights is
 *   done once in tflite_model.cpp, so the hot path never sees half floats.
 * * Convolutions use im2col + GEMM.  On Apple the GEMM is cblas_sgemm from
 *   Accelerate (highly tuned, multithreaded); elsewhere a small blocked
 *   row-dot kernel is used and parallelised over output rows.
 * * The kernels are deliberately dependency free (std::thread only) so the
 *   same code builds on Linux, macOS Intel/Apple Silicon and in the browser
 *   WebGPU build (vision runs on the CPU there as well).
 */
#include "vision/ml/tflite_kernels.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <thread>

#if defined(__APPLE__)
#include <Accelerate/Accelerate.h>
#define GENESIS_VISION_HAS_CBLAS 1
#endif

namespace Genesis
{
    namespace Vision
    {
        namespace ML
        {
            namespace
            {
                inline float applyActivation(float v, Activation a)
                {
                    switch (a)
                    {
                    case kActivationRelu: return v < 0.0f ? 0.0f : v;
                    case kActivationReluN1To1: return std::max(-1.0f, std::min(1.0f, v));
                    case kActivationRelu6: return std::max(0.0f, std::min(6.0f, v));
                    case kActivationTanh: return std::tanh(v);
                    case kActivationSignBit: return v < 0.0f ? -1.0f : (v > 0.0f ? 1.0f : 0.0f);
                    default: return v;
                    }
                }

                size_t product(const std::vector<int32_t> &shape)
                {
                    size_t p = 1;
                    for (int32_t d : shape) p *= (size_t)std::max<int32_t>(0, d);
                    return p;
                }

                std::vector<size_t> stridesOf(const std::vector<int32_t> &shape)
                {
                    std::vector<size_t> strides(shape.size(), 1);
                    for (int i = (int)shape.size() - 2; i >= 0; --i)
                        strides[(size_t)i] = strides[(size_t)i + 1] * (size_t)std::max<int32_t>(1, shape[(size_t)i + 1]);
                    return strides;
                }

                // Runs fn(begin,end) over [0,total) on up to `threads` workers.
                template <typename Fn>
                void parallelFor(size_t total, int threads, Fn &&fn)
                {
                    if (total == 0) return;
                    int nt = std::max(1, threads);
                    if (nt > 8) nt = 8;
                    if (nt <= 1 || total < 2048)
                    {
                        fn((size_t)0, total);
                        return;
                    }
                    std::vector<std::thread> workers;
                    workers.reserve((size_t)nt - 1);
                    const size_t chunk = (total + (size_t)nt - 1) / (size_t)nt;
                    for (int i = 1; i < nt; ++i)
                    {
                        size_t b = std::min(total, chunk * (size_t)i);
                        size_t e = std::min(total, b + chunk);
                        if (b >= e) break;
                        workers.emplace_back([&fn, b, e]() { fn(b, e); });
                    }
                    fn((size_t)0, std::min(total, chunk));
                    for (auto &t : workers) t.join();
                }

                // C[M,N] = A[M,K] * B[N,K]^T.  A/B/C are row major.
                void gemmABt(const float *a, const float *b, float *c, int M, int N, int K, int threads)
                {
#if defined(GENESIS_VISION_HAS_CBLAS)
                    cblas_sgemm(CblasRowMajor, CblasNoTrans, CblasTrans, M, N, K, 1.0f, a, K, b, K, 0.0f, c, N);
                    (void)threads;
#else
                    // Parallel over output rows.  Each row is a dot product
                    // against every filter row; the filter is small enough to
                    // stay in L2 for the bundled models.
                    parallelFor((size_t)M, threads, [&](size_t m0, size_t m1)
                                {
                        for (size_t m = m0; m < m1; ++m)
                        {
                            const float *arow = a + m * (size_t)K;
                            float *crow = c + m * (size_t)N;
                            for (int n = 0; n < N; ++n)
                            {
                                const float *brow = b + (size_t)n * K;
                                float sum = 0.0f;
                                int k = 0;
                                for (; k + 4 <= K; k += 4)
                                    sum += arow[k] * brow[k] + arow[k + 1] * brow[k + 1] +
                                           arow[k + 2] * brow[k + 2] + arow[k + 3] * brow[k + 3];
                                for (; k < K; ++k) sum += arow[k] * brow[k];
                                crow[n] = sum;
                            }
                        } });
                    (void)threads;
#endif
                }

                void broadcastShapes(const std::vector<int32_t> &a, const std::vector<int32_t> &b,
                                     std::vector<int32_t> &out)
                {
                    const size_t rank = std::max(a.size(), b.size());
                    out.assign(rank, 1);
                    for (size_t i = 0; i < rank; ++i)
                    {
                        const size_t ai = i + a.size() >= rank ? i + a.size() - rank : SIZE_MAX;
                        const size_t bi = i + b.size() >= rank ? i + b.size() - rank : SIZE_MAX;
                        const int32_t ad = ai == SIZE_MAX ? 1 : a[ai];
                        const int32_t bd = bi == SIZE_MAX ? 1 : b[bi];
                        out[i] = ad == 1 ? bd : ad;
                    }
                }
            } // namespace

            void convOutputSize(int in_h, int in_w, int kernel_h, int kernel_w, int stride_h, int stride_w,
                                int dilation_h, int dilation_w, Padding padding, int &out_h, int &out_w)
            {
                const int eff_h = (kernel_h - 1) * dilation_h + 1;
                const int eff_w = (kernel_w - 1) * dilation_w + 1;
                if (padding == kPaddingSame)
                {
                    out_h = (in_h + stride_h - 1) / stride_h;
                    out_w = (in_w + stride_w - 1) / stride_w;
                }
                else
                {
                    out_h = std::max(0, (in_h - eff_h) / stride_h + 1);
                    out_w = std::max(0, (in_w - eff_w) / stride_w + 1);
                }
            }

            bool conv2D(const float *input, int in_h, int in_w, int in_c,
                        const float *filter, int out_c, int kernel_h, int kernel_w,
                        int stride_h, int stride_w, int dilation_h, int dilation_w, Padding padding,
                        const float *bias, Activation activation, float *output,
                        KernelScratch &scratch, int threads, std::string *error)
            {
                if (!input || !filter || !output)
                {
                    if (error) *error = "conv2D: null tensor";
                    return false;
                }
                int out_h = 0, out_w = 0;
                convOutputSize(in_h, in_w, kernel_h, kernel_w, stride_h, stride_w,
                               dilation_h, dilation_w, padding, out_h, out_w);
                const int eff_h = (kernel_h - 1) * dilation_h + 1;
                const int eff_w = (kernel_w - 1) * dilation_w + 1;
                int pad_top = 0, pad_left = 0;
                if (padding == kPaddingSame)
                {
                    const int pad_h = std::max(0, (out_h - 1) * stride_h + eff_h - in_h);
                    const int pad_w = std::max(0, (out_w - 1) * stride_w + eff_w - in_w);
                    pad_top = pad_h / 2;
                    pad_left = pad_w / 2;
                }
                const int K = kernel_h * kernel_w * in_c;
                const size_t M = (size_t)out_h * (size_t)out_w;
                if (M == 0 || out_c == 0) return true;

                scratch.buffer.resize(M * (size_t)K);
                float *col = scratch.buffer.data();

                // im2col: row (oy*out_w+ox), column (ky*kw + kx)*in_c + ci
                parallelFor((size_t)out_h, threads, [&](size_t y0, size_t y1)
                            {
                    for (size_t oy = y0; oy < y1; ++oy)
                    {
                        for (int ox = 0; ox < out_w; ++ox)
                        {
                            float *dst = col + ((size_t)oy * out_w + ox) * (size_t)K;
                            for (int ky = 0; ky < kernel_h; ++ky)
                            {
                                const int iy = (int)oy * stride_h - pad_top + ky * dilation_h;
                                for (int kx = 0; kx < kernel_w; ++kx)
                                {
                                    const int ix = ox * stride_w - pad_left + kx * dilation_w;
                                    const bool inside = (unsigned)iy < (unsigned)in_h && (unsigned)ix < (unsigned)in_w;
                                    const float *src = inside ? input + ((size_t)iy * in_w + ix) * (size_t)in_c : nullptr;
                                    float *cdst = dst + (size_t)(ky * kernel_w + kx) * in_c;
                                    if (src)
                                        std::memcpy(cdst, src, sizeof(float) * (size_t)in_c);
                                    else
                                        std::memset(cdst, 0, sizeof(float) * (size_t)in_c);
                                }
                            }
                        }
                    } });

                gemmABt(col, filter, output, (int)M, out_c, K, threads);

                // Bias + activation.
                parallelFor(M, threads, [&](size_t m0, size_t m1)
                            {
                    for (size_t m = m0; m < m1; ++m)
                    {
                        float *row = output + m * (size_t)out_c;
                        for (int c = 0; c < out_c; ++c)
                        {
                            float v = row[c] + (bias ? bias[c] : 0.0f);
                            row[c] = applyActivation(v, activation);
                        }
                    } });
                return true;
            }

            bool depthwiseConv2D(const float *input, int in_h, int in_w, int channels,
                                 const float *filter, int kernel_h, int kernel_w, int depth_multiplier,
                                 int stride_h, int stride_w, int dilation_h, int dilation_w, Padding padding,
                                 const float *bias, Activation activation, float *output,
                                 int threads, std::string *error)
            {
                if (!input || !filter || !output || channels <= 0 || depth_multiplier <= 0)
                {
                    if (error) *error = "depthwiseConv2D: invalid tensor";
                    return false;
                }
                int out_h = 0, out_w = 0;
                convOutputSize(in_h, in_w, kernel_h, kernel_w, stride_h, stride_w,
                               dilation_h, dilation_w, padding, out_h, out_w);
                const int eff_h = (kernel_h - 1) * dilation_h + 1;
                const int eff_w = (kernel_w - 1) * dilation_w + 1;
                int pad_top = 0, pad_left = 0;
                if (padding == kPaddingSame)
                {
                    const int pad_h = std::max(0, (out_h - 1) * stride_h + eff_h - in_h);
                    const int pad_w = std::max(0, (out_w - 1) * stride_w + eff_w - in_w);
                    pad_top = pad_h / 2;
                    pad_left = pad_w / 2;
                }
                const int out_c = channels * depth_multiplier;

                parallelFor((size_t)out_h, threads, [&](size_t y0, size_t y1)
                            {
                    for (size_t oy = y0; oy < y1; ++oy)
                    {
                        for (int ox = 0; ox < out_w; ++ox)
                        {
                            float *dst = output + ((size_t)oy * out_w + ox) * (size_t)out_c;
                            for (int oc = 0; oc < out_c; ++oc)
                                dst[oc] = bias ? bias[oc] : 0.0f;
                            for (int ky = 0; ky < kernel_h; ++ky)
                            {
                                const int iy = (int)oy * stride_h - pad_top + ky * dilation_h;
                                if ((unsigned)iy >= (unsigned)in_h) continue;
                                for (int kx = 0; kx < kernel_w; ++kx)
                                {
                                    const int ix = ox * stride_w - pad_left + kx * dilation_w;
                                    if ((unsigned)ix >= (unsigned)in_w) continue;
                                    const float *src = input + ((size_t)iy * in_w + ix) * (size_t)channels;
                                    const float *w = filter + (size_t)(ky * kernel_w + kx) * (size_t)out_c;
                                    for (int oc = 0; oc < out_c; ++oc)
                                        dst[oc] += src[oc / depth_multiplier] * w[oc];
                                }
                            }
                            for (int oc = 0; oc < out_c; ++oc)
                                dst[oc] = applyActivation(dst[oc], activation);
                        }
                    } });
                return true;
            }

            bool fullyConnected(const float *input, int batch, int input_features,
                                const float *filter, int output_features, const float *bias,
                                Activation activation, float *output, int threads, std::string *error)
            {
                if (!input || !filter || !output || input_features <= 0 || output_features <= 0)
                {
                    if (error) *error = "fullyConnected: invalid tensor";
                    return false;
                }
                gemmABt(input, filter, output, batch, output_features, input_features, threads);
                for (int m = 0; m < batch; ++m)
                {
                    float *row = output + (size_t)m * output_features;
                    for (int c = 0; c < output_features; ++c)
                        row[c] = applyActivation(row[c] + (bias ? bias[c] : 0.0f), activation);
                }
                return true;
            }

            bool maxPool2D(const float *input, int in_h, int in_w, int channels,
                           int kernel_h, int kernel_w, int stride_h, int stride_w, Padding padding,
                           Activation activation, float *output, std::string *error)
            {
                if (!input || !output)
                {
                    if (error) *error = "maxPool2D: null tensor";
                    return false;
                }
                int out_h = 0, out_w = 0;
                convOutputSize(in_h, in_w, kernel_h, kernel_w, stride_h, stride_w, 1, 1, padding, out_h, out_w);
                int pad_top = 0, pad_left = 0;
                if (padding == kPaddingSame)
                {
                    const int pad_h = std::max(0, (out_h - 1) * stride_h + kernel_h - in_h);
                    const int pad_w = std::max(0, (out_w - 1) * stride_w + kernel_w - in_w);
                    pad_top = pad_h / 2;
                    pad_left = pad_w / 2;
                }
                for (int oy = 0; oy < out_h; ++oy)
                {
                    for (int ox = 0; ox < out_w; ++ox)
                    {
                        float *dst = output + ((size_t)oy * out_w + ox) * (size_t)channels;
                        for (int c = 0; c < channels; ++c) dst[c] = -std::numeric_limits<float>::infinity();
                        for (int ky = 0; ky < kernel_h; ++ky)
                        {
                            const int iy = oy * stride_h - pad_top + ky;
                            if ((unsigned)iy >= (unsigned)in_h) continue;
                            for (int kx = 0; kx < kernel_w; ++kx)
                            {
                                const int ix = ox * stride_w - pad_left + kx;
                                if ((unsigned)ix >= (unsigned)in_w) continue;
                                const float *src = input + ((size_t)iy * in_w + ix) * (size_t)channels;
                                for (int c = 0; c < channels; ++c) dst[c] = std::max(dst[c], src[c]);
                            }
                        }
                        for (int c = 0; c < channels; ++c) dst[c] = applyActivation(dst[c], activation);
                    }
                }
                return true;
            }

            bool resizeBilinear(const float *input, int in_h, int in_w, int channels,
                                int out_h, int out_w, bool align_corners, bool half_pixel_centers,
                                float *output)
            {
                if (!input || !output || in_h <= 0 || in_w <= 0 || out_h <= 0 || out_w <= 0) return false;
                const float height_scale = align_corners ? (out_h > 1 ? (float)(in_h - 1) / (float)(out_h - 1) : 0.0f)
                                                         : (float)in_h / (float)out_h;
                const float width_scale = align_corners ? (out_w > 1 ? (float)(in_w - 1) / (float)(out_w - 1) : 0.0f)
                                                        : (float)in_w / (float)out_w;
                for (int oy = 0; oy < out_h; ++oy)
                {
                    float sy = 0.0f;
                    if (align_corners)
                        sy = (float)oy * height_scale;
                    else if (half_pixel_centers)
                        sy = ((float)oy + 0.5f) * height_scale - 0.5f;
                    else
                        sy = (float)oy * height_scale;
                    if (sy < 0.0f) sy = 0.0f;
                    const int y0 = std::min((int)std::floor(sy), in_h - 1);
                    const int y1 = std::min(y0 + 1, in_h - 1);
                    const float fy = sy - (float)y0;
                    for (int ox = 0; ox < out_w; ++ox)
                    {
                        float sx = 0.0f;
                        if (align_corners)
                            sx = (float)ox * width_scale;
                        else if (half_pixel_centers)
                            sx = ((float)ox + 0.5f) * width_scale - 0.5f;
                        else
                            sx = (float)ox * width_scale;
                        if (sx < 0.0f) sx = 0.0f;
                        const int x0 = std::min((int)std::floor(sx), in_w - 1);
                        const int x1 = std::min(x0 + 1, in_w - 1);
                        const float fx = sx - (float)x0;
                        const float *p00 = input + ((size_t)y0 * in_w + x0) * channels;
                        const float *p01 = input + ((size_t)y0 * in_w + x1) * channels;
                        const float *p10 = input + ((size_t)y1 * in_w + x0) * channels;
                        const float *p11 = input + ((size_t)y1 * in_w + x1) * channels;
                        float *dst = output + ((size_t)oy * out_w + ox) * channels;
                        for (int c = 0; c < channels; ++c)
                        {
                            const float top = p00[c] + (p01[c] - p00[c]) * fx;
                            const float bottom = p10[c] + (p11[c] - p10[c]) * fx;
                            dst[c] = top + (bottom - top) * fy;
                        }
                    }
                }
                return true;
            }

            bool pad(const float *input, const std::vector<int32_t> &shape,
                     const std::vector<int32_t> &paddings, float pad_value,
                     float *output, const std::vector<int32_t> &out_shape)
            {
                if (!input || !output || shape.size() != out_shape.size() || paddings.size() < shape.size() * 2)
                    return false;
                const size_t rank = shape.size();
                std::vector<size_t> in_strides = stridesOf(shape);
                std::vector<size_t> out_strides = stridesOf(out_shape);
                const size_t total = product(out_shape);
                std::vector<int32_t> coord(rank, 0);
                for (size_t i = 0; i < total; ++i)
                {
                    size_t rem = i;
                    size_t in_off = 0;
                    bool inside = true;
                    for (size_t d = 0; d < rank; ++d)
                    {
                        const int32_t c = (int32_t)(rem / out_strides[d]);
                        rem -= (size_t)c * out_strides[d];
                        const int32_t ic = c - paddings[d * 2];
                        if (ic < 0 || ic >= shape[d]) inside = false;
                        if (ic >= 0 && ic < shape[d]) in_off += (size_t)ic * in_strides[d];
                    }
                    output[i] = inside ? input[in_off] : pad_value;
                }
                return true;
            }

            bool binary(const float *a, const std::vector<int32_t> &a_shape,
                        const float *b, const std::vector<int32_t> &b_shape,
                        BinaryOp op, float *out, const std::vector<int32_t> &out_shape)
            {
                if (!a || !b || !out) return false;
                const size_t total = product(out_shape);
                if (total == 0) return true;

                auto apply = [op](float x, float y) -> float
                {
                    switch (op)
                    {
                    case kBinaryAdd: return x + y;
                    case kBinarySub: return x - y;
                    case kBinaryMul: return x * y;
                    case kBinaryDiv: return x / y;
                    case kBinaryMaximum: return x > y ? x : y;
                    case kBinarySquaredDifference: { const float d = x - y; return d * d; }
                    default: return x + y;
                    }
                };

                // Fast path: identical shapes.
                if (a_shape == out_shape && b_shape == out_shape)
                {
                    for (size_t i = 0; i < total; ++i) out[i] = apply(a[i], b[i]);
                    return true;
                }
                // Fast path: scalar rhs.
                if (product(b_shape) == 1)
                {
                    const float s = b[0];
                    for (size_t i = 0; i < total; ++i) out[i] = apply(a[i], s);
                    return true;
                }
                // Fast path: scalar lhs.
                if (product(a_shape) == 1)
                {
                    const float s = a[0];
                    for (size_t i = 0; i < total; ++i) out[i] = apply(s, b[i]);
                    return true;
                }
                // Fast path: rhs is a channel vector broadcast along the last dim.
                if (b_shape.size() == 1 && !out_shape.empty() && b_shape[0] == out_shape.back() &&
                    product(a_shape) == total)
                {
                    const size_t ch = (size_t)b_shape[0];
                    for (size_t i = 0; i < total; ++i) out[i] = apply(a[i], b[i % ch]);
                    return true;
                }

                // Generic numpy broadcasting.  Shapes here are small (face
                // blendshape / gesture models), so a straightforward coordinate
                // decode is fast enough; the common same-shape and scalar cases
                // are handled above.
                const size_t rank = out_shape.size();
                const std::vector<size_t> out_strides = stridesOf(out_shape);
                const std::vector<size_t> a_in_strides = stridesOf(a_shape);
                const std::vector<size_t> b_in_strides = stridesOf(b_shape);
                std::vector<size_t> a_strides(rank, 0);
                std::vector<size_t> b_strides(rank, 0);
                for (size_t i = 0; i < a_shape.size(); ++i)
                {
                    const size_t d = i + rank - a_shape.size();
                    a_strides[d] = a_shape[i] == 1 ? 0 : a_in_strides[i];
                }
                for (size_t i = 0; i < b_shape.size(); ++i)
                {
                    const size_t d = i + rank - b_shape.size();
                    b_strides[d] = b_shape[i] == 1 ? 0 : b_in_strides[i];
                }
                std::vector<int32_t> coord(rank, 0);
                size_t a_off = 0, b_off = 0;
                for (size_t i = 0; i < total; ++i)
                {
                    out[i] = apply(a[a_off], b[b_off]);
                    // Increment the mixed-radix odometer from the last axis.
                    for (size_t d = rank; d-- > 0;)
                    {
                        coord[d]++;
                        a_off += a_strides[d];
                        b_off += b_strides[d];
                        if (coord[d] < out_shape[d]) break;
                        a_off -= a_strides[d] * (size_t)out_shape[d];
                        b_off -= b_strides[d] * (size_t)out_shape[d];
                        coord[d] = 0;
                    }
                }
                return true;
            }

            bool unary(const float *input, size_t count, UnaryOp op, const float *alpha,
                       int alpha_channels, float *output)
            {
                if (!input || !output) return false;
                const size_t last_dim = alpha_channels > 0 ? (size_t)alpha_channels : 1;
                switch (op)
                {
                case kUnaryNeg:
                    for (size_t i = 0; i < count; ++i) output[i] = -input[i];
                    break;
                case kUnaryRelu:
                    for (size_t i = 0; i < count; ++i) output[i] = std::max(0.0f, input[i]);
                    break;
                case kUnaryRelu6:
                    for (size_t i = 0; i < count; ++i) output[i] = std::max(0.0f, std::min(6.0f, input[i]));
                    break;
                case kUnaryLogistic:
                    for (size_t i = 0; i < count; ++i)
                    {
                        const float v = input[i];
                        output[i] = v >= 0.0f ? 1.0f / (1.0f + std::exp(-v))
                                              : std::exp(v) / (1.0f + std::exp(v));
                    }
                    break;
                case kUnarySqrt:
                    for (size_t i = 0; i < count; ++i) output[i] = std::sqrt(std::max(0.0f, input[i]));
                    break;
                case kUnaryRsqrt:
                    for (size_t i = 0; i < count; ++i) output[i] = 1.0f / std::sqrt(std::max(1e-12f, input[i]));
                    break;
                case kUnaryPrelu:
                {
                    if (!alpha) return false;
                    // Alpha is [1,1,C] or [C]: broadcast over the last dim.
                    // Caller passes last_dim in `count`? We derive it from the
                    // alpha layout in the model caller instead.  Here we use
                    // the convention that alpha has the channel count and the
                    // caller only invokes PRELU with known channel count.
                    for (size_t i = 0; i < count; ++i)
                        output[i] = input[i] >= 0.0f ? input[i] : input[i] * alpha[i % last_dim];
                    break;
                }
                default:
                    return false;
                }
                return true;
            }

            bool softmax(const float *input, int outer, int depth, float beta, float *output)
            {
                if (!input || !output || depth <= 0) return false;
                for (int o = 0; o < outer; ++o)
                {
                    const float *src = input + (size_t)o * depth;
                    float *dst = output + (size_t)o * depth;
                    float max_v = -std::numeric_limits<float>::infinity();
                    for (int i = 0; i < depth; ++i) max_v = std::max(max_v, src[i] * beta);
                    float sum = 0.0f;
                    for (int i = 0; i < depth; ++i)
                    {
                        dst[i] = std::exp(src[i] * beta - max_v);
                        sum += dst[i];
                    }
                    const float inv = sum > 0.0f ? 1.0f / sum : 0.0f;
                    for (int i = 0; i < depth; ++i) dst[i] *= inv;
                }
                return true;
            }

            bool reduce(const float *input, const std::vector<int32_t> &shape,
                        const std::vector<int32_t> &axes, bool keep_dims, ReduceOp op,
                        float *output, const std::vector<int32_t> &out_shape)
            {
                if (!input || !output) return false;
                const size_t rank = shape.size();
                std::vector<bool> reduced(rank, false);
                for (int32_t a : axes)
                {
                    int32_t ax = a < 0 ? a + (int32_t)rank : a;
                    if (ax >= 0 && ax < (int32_t)rank) reduced[(size_t)ax] = true;
                }
                // Full rank shape with reduced dims set to 1.  This maps to the
                // compact output layout for keep_dims=false as well.
                std::vector<int32_t> full_shape(rank, 1);
                size_t reduce_count = 1;
                for (size_t d = 0; d < rank; ++d)
                {
                    if (!reduced[d]) full_shape[d] = shape[d];
                    else reduce_count *= (size_t)std::max<int32_t>(1, shape[d]);
                }
                (void)keep_dims;
                (void)out_shape;
                const std::vector<size_t> in_strides = stridesOf(shape);
                const std::vector<size_t> out_strides = stridesOf(full_shape);
                const size_t out_count = product(full_shape);
                std::vector<float> acc(out_count);
                if (op == kReduceMean || op == kReduceSum)
                    std::fill(acc.begin(), acc.end(), 0.0f);
                else if (op == kReduceMax)
                    std::fill(acc.begin(), acc.end(), -std::numeric_limits<float>::infinity());
                else
                    std::fill(acc.begin(), acc.end(), std::numeric_limits<float>::infinity());

                const size_t total = product(shape);
                std::vector<int32_t> coord(rank, 0);
                std::vector<size_t> out_strides_padded = stridesOf(full_shape);
                for (size_t i = 0; i < total; ++i)
                {
                    size_t rem = i;
                    size_t o = 0;
                    for (size_t d = 0; d < rank; ++d)
                    {
                        const int32_t c = (int32_t)(rem / in_strides[d]);
                        rem -= (size_t)c * in_strides[d];
                        if (!reduced[d]) o += (size_t)c * out_strides_padded[d];
                    }
                    const float v = input[i];
                    switch (op)
                    {
                    case kReduceMean:
                    case kReduceSum: acc[o] += v; break;
                    case kReduceMax: acc[o] = std::max(acc[o], v); break;
                    case kReduceMin: acc[o] = std::min(acc[o], v); break;
                    }
                }
                const float divisor = (op == kReduceMean && reduce_count > 0) ? 1.0f / (float)reduce_count : 1.0f;
                for (size_t i = 0; i < out_count; ++i) output[i] = acc[i] * divisor;
                return true;
            }

            bool concatenate(const std::vector<const float *> &inputs,
                             const std::vector<std::vector<int32_t>> &input_shapes,
                             int axis, float *output, const std::vector<int32_t> &out_shape)
            {
                if (!output || inputs.empty() || inputs.size() != input_shapes.size()) return false;
                const size_t rank = out_shape.size();
                if (rank == 0) return false;
                int ax = axis < 0 ? axis + (int32_t)rank : axis;
                if (ax < 0 || ax >= (int32_t)rank) return false;
                std::vector<size_t> out_strides = stridesOf(out_shape);
                // Outer count = product of dims before axis, inner = dims after.
                size_t outer = 1, inner = 1;
                for (int d = 0; d < ax; ++d) outer *= (size_t)std::max<int32_t>(1, out_shape[(size_t)d]);
                for (size_t d = (size_t)ax + 1; d < rank; ++d) inner *= (size_t)std::max<int32_t>(1, out_shape[d]);
                const size_t out_axis_dim = (size_t)std::max<int32_t>(1, out_shape[(size_t)ax]);

                size_t axis_offset = 0;
                for (size_t t = 0; t < inputs.size(); ++t)
                {
                    const auto &s = input_shapes[t];
                    if (!inputs[t] || s.size() != rank) return false;
                    const size_t in_axis_dim = (size_t)std::max<int32_t>(1, s[(size_t)ax]);
                    size_t in_inner = 1;
                    for (size_t d = (size_t)ax + 1; d < rank; ++d)
                        in_inner *= (size_t)std::max<int32_t>(1, s[d]);
                    for (size_t o = 0; o < outer; ++o)
                    {
                        const float *src = inputs[t] + o * in_axis_dim * in_inner;
                        for (size_t a = 0; a < in_axis_dim; ++a)
                        {
                            float *dst = output + o * out_axis_dim * inner + (axis_offset + a) * inner;
                            std::memcpy(dst, src + a * in_inner, sizeof(float) * in_inner);
                        }
                    }
                    axis_offset += in_axis_dim;
                }
                (void)out_strides;
                return true;
            }

            bool transpose(const float *input, const std::vector<int32_t> &shape,
                           const std::vector<int32_t> &perm, float *output,
                           const std::vector<int32_t> &out_shape)
            {
                if (!input || !output || shape.size() != perm.size()) return false;
                const size_t rank = shape.size();
                const std::vector<size_t> in_strides = stridesOf(shape);
                const std::vector<size_t> out_strides = stridesOf(out_shape);
                const size_t total = product(out_shape);
                for (size_t i = 0; i < total; ++i)
                {
                    size_t rem = i, in_off = 0;
                    for (size_t d = 0; d < rank; ++d)
                    {
                        const size_t c = rem / out_strides[d];
                        rem -= c * out_strides[d];
                        const int32_t pd = perm[d];
                        if (pd < 0 || pd >= (int32_t)rank) return false;
                        in_off += c * in_strides[(size_t)pd];
                    }
                    output[i] = input[in_off];
                }
                return true;
            }

            bool stridedSlice(const float *input, const std::vector<int32_t> &shape,
                              const std::vector<int32_t> &begin_in, const std::vector<int32_t> &end_in,
                              const std::vector<int32_t> &strides_in, int begin_mask, int end_mask,
                              int ellipsis_mask, int new_axis_mask, int shrink_axis_mask,
                              float *output, const std::vector<int32_t> &out_shape, std::string *error)
            {
                if (!input || !output) return false;
                if (ellipsis_mask != 0 || new_axis_mask != 0)
                {
                    if (error) *error = "stridedSlice: ellipsis/new_axis not supported";
                    return false;
                }
                const size_t rank = shape.size();
                // Fast path: no shrink and all dims fully selected.
                if (shrink_axis_mask == 0)
                {
                    bool identity = true;
                    for (size_t d = 0; d < rank; ++d)
                    {
                        const int32_t step = d < strides_in.size() && strides_in[d] ? strides_in[d] : 1;
                        const int32_t b = (begin_mask & (1 << d)) ? 0 : (d < begin_in.size() ? begin_in[d] : 0);
                        const int32_t e = (end_mask & (1 << d)) ? shape[d] : (d < end_in.size() ? end_in[d] : shape[d]);
                        if (step != 1 || b != 0 || e != shape[d]) identity = false;
                    }
                    if (identity && product(shape) == product(out_shape))
                    {
                        std::memcpy(output, input, sizeof(float) * product(shape));
                        return true;
                    }
                }

                // Build per-axis index lists (or a fixed index for shrink axes).
                std::vector<std::vector<int32_t>> indices(rank);
                std::vector<bool> shrink(rank, false);
                std::vector<int32_t> fixed_index(rank, 0);
                for (size_t d = 0; d < rank; ++d)
                {
                    const int32_t dim = shape[d];
                    const int32_t step = (d < strides_in.size() && strides_in[d] != 0) ? strides_in[d]
                                                                                      : 1;
                    int32_t b = (begin_mask & (1 << d)) ? (step > 0 ? 0 : dim - 1)
                                                        : (d < begin_in.size() ? begin_in[d] : (step > 0 ? 0 : dim - 1));
                    int32_t e = (end_mask & (1 << d)) ? (step > 0 ? dim : -dim - 1)
                                                      : (d < end_in.size() ? end_in[d] : (step > 0 ? dim : -dim - 1));
                    if (b < 0) b += dim;
                    if (e < 0 && !((end_mask & (1 << d)) && step < 0)) e += dim;
                    if (step > 0)
                    {
                        b = std::max(0, std::min(b, dim));
                        e = std::max(0, std::min(e, dim));
                    }
                    else
                    {
                        b = std::max(-1, std::min(b, dim - 1));
                        e = std::max(-1, std::min(e, dim - 1));
                    }
                    if (shrink_axis_mask & (1 << d))
                    {
                        shrink[d] = true;
                        fixed_index[d] = b;
                        continue;
                    }
                    if (step > 0)
                    {
                        for (int32_t v = b; v < e; v += step) indices[d].push_back(v);
                    }
                    else
                    {
                        for (int32_t v = b; v > e; v += step) indices[d].push_back(v);
                    }
                }
                // Compute the expected output shape and validate.
                std::vector<int32_t> expected;
                for (size_t d = 0; d < rank; ++d)
                    if (!shrink[d]) expected.push_back((int32_t)indices[d].size());
                if (expected != out_shape && !(expected.empty() && product(out_shape) == 0))
                {
                    if (error)
                        *error = "stridedSlice: output shape mismatch";
                    return false;
                }
                const std::vector<size_t> in_strides = stridesOf(shape);
                const std::vector<size_t> out_strides = stridesOf(out_shape);
                const size_t total = product(out_shape);
                for (size_t i = 0; i < total; ++i)
                {
                    size_t rem = i, in_off = 0;
                    size_t od = 0;
                    for (size_t d = 0; d < rank; ++d)
                    {
                        if (shrink[d])
                        {
                            in_off += (size_t)fixed_index[d] * in_strides[d];
                            continue;
                        }
                        const size_t c = rem / out_strides[od];
                        rem -= c * out_strides[od];
                        in_off += (size_t)indices[d][c] * in_strides[d];
                        ++od;
                    }
                    output[i] = input[in_off];
                }
                return true;
            }

            bool gather(const float *input, const std::vector<int32_t> &shape,
                        const int32_t *indices, int index_count, int axis,
                        float *output, const std::vector<int32_t> &out_shape)
            {
                (void)out_shape;
                if (!input || !indices || !output || shape.empty()) return false;
                const int rank = (int)shape.size();
                int ax = axis < 0 ? axis + rank : axis;
                if (ax < 0 || ax >= rank) return false;
                size_t outer = 1, inner = 1;
                for (int d = 0; d < ax; ++d) outer *= (size_t)std::max<int32_t>(1, shape[(size_t)d]);
                for (int d = ax + 1; d < rank; ++d) inner *= (size_t)std::max<int32_t>(1, shape[(size_t)d]);
                const size_t axis_dim = (size_t)std::max<int32_t>(1, shape[(size_t)ax]);
                for (size_t o = 0; o < outer; ++o)
                {
                    for (int j = 0; j < index_count; ++j)
                    {
                        int32_t idx = indices[j];
                        if (idx < 0) idx += (int32_t)axis_dim;
                        if (idx < 0 || idx >= (int32_t)axis_dim) return false;
                        const float *src = input + (o * axis_dim + (size_t)idx) * inner;
                        float *dst = output + (o * (size_t)index_count + (size_t)j) * inner;
                        std::memcpy(dst, src, sizeof(float) * inner);
                    }
                }
                return true;
            }

            bool unpackOne(const float *input, const std::vector<int32_t> &shape,
                           int axis, int index, float *output, size_t out_count)
            {
                if (!input || !output || shape.empty()) return false;
                const int rank = (int)shape.size();
                int ax = axis < 0 ? axis + rank : axis;
                if (ax < 0 || ax >= rank) return false;
                size_t outer = 1, inner = 1;
                for (int d = 0; d < ax; ++d) outer *= (size_t)std::max<int32_t>(1, shape[(size_t)d]);
                for (int d = ax + 1; d < rank; ++d) inner *= (size_t)std::max<int32_t>(1, shape[(size_t)d]);
                const size_t axis_dim = (size_t)std::max<int32_t>(1, shape[(size_t)ax]);
                if ((size_t)index >= axis_dim || out_count < outer * inner) return false;
                for (size_t o = 0; o < outer; ++o)
                {
                    const float *src = input + (o * axis_dim + (size_t)index) * inner;
                    std::memcpy(output + o * inner, src, sizeof(float) * inner);
                }
                return true;
            }

            void copyFloats(const float *input, size_t count, float *output)
            {
                if (input && output && count) std::memcpy(output, input, sizeof(float) * count);
            }

        } // namespace ML
    } // namespace Vision
} // namespace Genesis
