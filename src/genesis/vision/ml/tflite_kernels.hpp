/*
 * Genesis Render - TFLite operator kernels used by the bundled MediaPipe
 * models.  All tensors are NHWC / row-major float32.  Shapes are passed as
 * int32 vectors so the same kernels also serve the constant shape tensors of
 * the flatbuffer models.
 */
#ifndef __GENESIS_VISION_TFLITE_KERNELS_HPP__
#define __GENESIS_VISION_TFLITE_KERNELS_HPP__

#include <cstdint>
#include <string>
#include <vector>

namespace Genesis
{
    namespace Vision
    {
        namespace ML
        {
            enum Padding : int
            {
                kPaddingSame = 0,
                kPaddingValid = 1,
            };

            enum Activation : int
            {
                kActivationNone = 0,
                kActivationRelu = 1,
                kActivationReluN1To1 = 2,
                kActivationRelu6 = 3,
                kActivationTanh = 4,
                kActivationSignBit = 5,
            };

            struct KernelScratch
            {
                std::vector<float> buffer;
            };

            // Output spatial dimensions for a convolution (TFLite SAME/VALID).
            void convOutputSize(int in_h, int in_w, int kernel_h, int kernel_w, int stride_h, int stride_w,
                                int dilation_h, int dilation_w, Padding padding, int &out_h, int &out_w);

            bool conv2D(const float *input, int in_h, int in_w, int in_c,
                        const float *filter, int out_c, int kernel_h, int kernel_w,
                        int stride_h, int stride_w, int dilation_h, int dilation_w, Padding padding,
                        const float *bias, Activation activation, float *output,
                        KernelScratch &scratch, int threads, std::string *error);

            bool depthwiseConv2D(const float *input, int in_h, int in_w, int channels,
                                 const float *filter, int kernel_h, int kernel_w, int depth_multiplier,
                                 int stride_h, int stride_w, int dilation_h, int dilation_w, Padding padding,
                                 const float *bias, Activation activation, float *output,
                                 int threads, std::string *error);

            bool fullyConnected(const float *input, int batch, int input_features,
                                const float *filter, int output_features, const float *bias,
                                Activation activation, float *output, int threads, std::string *error);

            bool maxPool2D(const float *input, int in_h, int in_w, int channels,
                           int kernel_h, int kernel_w, int stride_h, int stride_w, Padding padding,
                           Activation activation, float *output, std::string *error);

            bool resizeBilinear(const float *input, int in_h, int in_w, int channels,
                                int out_h, int out_w, bool align_corners, bool half_pixel_centers,
                                float *output);

            bool pad(const float *input, const std::vector<int32_t> &shape,
                     const std::vector<int32_t> &paddings, float pad_value,
                     float *output, const std::vector<int32_t> &out_shape);

            // Element-wise binary ops with numpy-style broadcasting.
            enum BinaryOp
            {
                kBinaryAdd = 0,
                kBinarySub = 1,
                kBinaryMul = 2,
                kBinaryDiv = 3,
                kBinaryMaximum = 4,
                kBinarySquaredDifference = 5,
            };

            bool binary(const float *a, const std::vector<int32_t> &a_shape,
                        const float *b, const std::vector<int32_t> &b_shape,
                        BinaryOp op, float *out, const std::vector<int32_t> &out_shape);

            // Unary ops.  PRELU uses `alpha` broadcast over the last dimension.
            enum UnaryOp
            {
                kUnaryNeg = 0,
                kUnaryRelu = 1,
                kUnaryRelu6 = 2,
                kUnaryLogistic = 3,
                kUnarySqrt = 4,
                kUnaryRsqrt = 5,
                kUnaryPrelu = 6,
            };

            // `alpha_channels` is the PRELU slope vector length (broadcast over
            // the last dimension); ignored for the other ops.
            bool unary(const float *input, size_t count, UnaryOp op, const float *alpha,
                       int alpha_channels, float *output);

            bool softmax(const float *input, int outer, int depth, float beta, float *output);

            enum ReduceOp
            {
                kReduceMean = 0,
                kReduceSum = 1,
                kReduceMax = 2,
                kReduceMin = 3,
            };

            bool reduce(const float *input, const std::vector<int32_t> &shape,
                        const std::vector<int32_t> &axes, bool keep_dims, ReduceOp op,
                        float *output, const std::vector<int32_t> &out_shape);

            bool concatenate(const std::vector<const float *> &inputs,
                             const std::vector<std::vector<int32_t>> &input_shapes,
                             int axis, float *output, const std::vector<int32_t> &out_shape);

            bool transpose(const float *input, const std::vector<int32_t> &shape,
                           const std::vector<int32_t> &perm, float *output,
                           const std::vector<int32_t> &out_shape);

            bool stridedSlice(const float *input, const std::vector<int32_t> &shape,
                              const std::vector<int32_t> &begin, const std::vector<int32_t> &end,
                              const std::vector<int32_t> &strides, int begin_mask, int end_mask,
                              int ellipsis_mask, int new_axis_mask, int shrink_axis_mask,
                              float *output, const std::vector<int32_t> &out_shape, std::string *error);

            bool gather(const float *input, const std::vector<int32_t> &shape,
                        const int32_t *indices, int index_count, int axis,
                        float *output, const std::vector<int32_t> &out_shape);

            bool unpackOne(const float *input, const std::vector<int32_t> &shape,
                           int axis, int index, float *output, size_t out_count);

            // Copies `count` floats; used by RESHAPE and DEQUANTIZE.
            void copyFloats(const float *input, size_t count, float *output);

        } // namespace ML
    } // namespace Vision
} // namespace Genesis

#endif /* __GENESIS_VISION_TFLITE_KERNELS_HPP__ */
