/*
 * Genesis Render - TFLite flatbuffer model loader / interpreter.
 *
 * See tflite_model.hpp for the supported operator set and design rationale.
 */
#include "vision/ml/tflite_model.hpp"
#include "vision/ml/tflite_kernels.hpp"
#include "vision/ml/tflite_schema_generated.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <thread>

namespace Genesis
{
    namespace Vision
    {
        namespace ML
        {
            namespace
            {
                float halfToFloat(uint16_t h)
                {
                    const uint32_t sign = (uint32_t)(h & 0x8000u) << 16;
                    uint32_t exponent = (h >> 10) & 0x1fu;
                    uint32_t mantissa = h & 0x03ffu;
                    if (exponent == 0)
                    {
                        if (mantissa == 0) return 0.0f;
                        // Subnormal half.
                        const float v = (float)mantissa * (1.0f / 16777216.0f); // 2^-24
                        return (h & 0x8000u) ? -v : v;
                    }
                    if (exponent == 31)
                    {
                        uint32_t bits = sign | 0x7f800000u | (mantissa << 13);
                        float f;
                        std::memcpy(&f, &bits, sizeof(f));
                        return f;
                    }
                    const uint32_t bits = sign | ((exponent + 112u) << 23) | (mantissa << 13);
                    float f;
                    std::memcpy(&f, &bits, sizeof(f));
                    return f;
                }

                size_t elementCount(const std::vector<int32_t> &shape)
                {
                    size_t n = 1;
                    for (int32_t d : shape) n *= (size_t)std::max<int32_t>(0, d);
                    return shape.empty() ? 1 : n;
                }

                std::vector<int32_t> shapeOf(const tflite::Tensor *t)
                {
                    std::vector<int32_t> shape;
                    if (!t || !t->shape()) return shape;
                    shape.resize((size_t)t->shape()->size());
                    for (flatbuffers::uoffset_t i = 0; i < t->shape()->size(); ++i)
                        shape[(size_t)i] = t->shape()->Get(i);
                    return shape;
                }

                std::vector<int32_t> readIntTensor(const Tensor &t)
                {
                    std::vector<int32_t> values;
                    const size_t count = t.elementCount();
                    if (t.type == kTensorInt32)
                    {
                        const int32_t *src = t.ints();
                        if (src) values.assign(src, src + count);
                    }
                    else if (t.type == kTensorInt64 && t.data)
                    {
                        const int64_t *src = static_cast<const int64_t *>(t.data);
                        values.resize(count);
                        for (size_t i = 0; i < count; ++i) values[i] = (int32_t)src[i];
                    }
                    return values;
                }

                void applyActivationArray(float *data, size_t count, Activation activation)
                {
                    if (activation == kActivationNone) return;
                    for (size_t i = 0; i < count; ++i)
                    {
                        float v = data[i];
                        switch (activation)
                        {
                        case kActivationRelu: data[i] = v < 0.0f ? 0.0f : v; break;
                        case kActivationReluN1To1: data[i] = std::max(-1.0f, std::min(1.0f, v)); break;
                        case kActivationRelu6: data[i] = std::max(0.0f, std::min(6.0f, v)); break;
                        case kActivationTanh: data[i] = std::tanh(v); break;
                        default: break;
                        }
                    }
                }

                const char *builtinName(int32_t code)
                {
                    return tflite::EnumNameBuiltinOperator((tflite::BuiltinOperator)code);
                }

                // Older TFLite converters only populate deprecated_builtin_code
                // (int8); newer ones use builtin_code (int32).  Mirror the
                // reference resolver's fallback.
                int32_t effectiveBuiltinCode(const tflite::OperatorCode *opcode)
                {
                    if (!opcode) return (int32_t)tflite::BuiltinOperator_ADD;
                    const int32_t code = (int32_t)opcode->builtin_code();
                    // The reference resolver uses the int32 field only for the
                    // extended operator range; older models leave it at 0.
                    if (code < (int32_t)tflite::BuiltinOperator_PLACEHOLDER_FOR_GREATER_OP_CODES)
                        return (int32_t)opcode->deprecated_builtin_code();
                    return code;
                }
            } // namespace

            size_t Tensor::elementCount() const
            {
                return ML::elementCount(shape);
            }

            int32_t Tensor::dim(int index) const
            {
                if (shape.empty()) return 1;
                if (index < 0) index += (int)shape.size();
                if (index < 0 || index >= (int)shape.size()) return 1;
                return shape[(size_t)index];
            }

            const float *Tensor::floats() const
            {
                if (!f32.empty()) return f32.data();
                return static_cast<const float *>(data);
            }

            float *Tensor::floats()
            {
                if (!f32.empty()) return f32.data();
                return const_cast<float *>(static_cast<const float *>(data));
            }

            const int32_t *Tensor::ints() const
            {
                if (!i32.empty()) return i32.data();
                return static_cast<const int32_t *>(data);
            }

            struct Interpreter::Impl
            {
                std::vector<uint8_t> file;
                const tflite::Model *model = nullptr;
                const tflite::SubGraph *subgraph = nullptr;
                std::vector<Tensor> tensors;
                std::vector<const tflite::Operator *> operators;
                std::vector<int32_t> inputs;
                std::vector<int32_t> outputs;
                KernelScratch scratch;
                int threads = 4;
                bool loaded = false;
                std::string error;
                double last_ms = 0.0;

                void fail(const std::string &message)
                {
                    error = message;
                }

                Tensor *tensor(int32_t index)
                {
                    if (index < 0 || (size_t)index >= tensors.size()) return nullptr;
                    return &tensors[(size_t)index];
                }

                bool load(std::string *out_error)
                {
                    if (!model) return false;
                    if (!tflite::ModelBufferHasIdentifier(file.data()) &&
                        !tflite::SizePrefixedModelBufferHasIdentifier(file.data()))
                    {
                        fail("not a TFL3 flatbuffer");
                        return false;
                    }
                    if (model->subgraphs() == nullptr || model->subgraphs()->size() == 0)
                    {
                        fail("model has no subgraph");
                        return false;
                    }
                    subgraph = model->subgraphs()->Get(0);
                    if (!subgraph) return false;

                    const auto *tensor_vec = subgraph->tensors();
                    const size_t tensor_count = tensor_vec ? tensor_vec->size() : 0;
                    tensors.clear();
                    tensors.resize(tensor_count);
                    for (size_t i = 0; i < tensor_count; ++i)
                    {
                        const tflite::Tensor *t = tensor_vec->Get(i);
                        Tensor &dst = tensors[i];
                        dst.shape = shapeOf(t);
                        dst.type = t->type();
                        const tflite::Buffer *buffer = nullptr;
                        if (model->buffers() && (size_t)t->buffer() < model->buffers()->size())
                            buffer = model->buffers()->Get(t->buffer());
                        const uint8_t *data = (buffer && buffer->data() && buffer->data()->size() > 0)
                                                  ? buffer->data()->data()
                                                  : nullptr;
                        const size_t bytes = (buffer && buffer->data()) ? buffer->data()->size() : 0;
                        dst.is_constant = data != nullptr;

                        if (dst.is_constant && dst.type == kTensorFloat16)
                        {
                            // Dequantise float16 weights once; the hot path is float32.
                            const size_t count = dst.elementCount();
                            dst.f32.resize(count);
                            const uint16_t *src = reinterpret_cast<const uint16_t *>(data);
                            for (size_t k = 0; k < count; ++k) dst.f32[k] = halfToFloat(src[k]);
                            dst.type = kTensorFloat32;
                            dst.data = dst.f32.data();
                            dst.data_bytes = dst.f32.size() * sizeof(float);
                        }
                        else if (dst.is_constant)
                        {
                            dst.data = data;
                            dst.data_bytes = bytes;
                        }
                        else
                        {
                            const size_t count = dst.elementCount();
                            if (dst.type == kTensorFloat32)
                            {
                                dst.f32.assign(count, 0.0f);
                                dst.data = dst.f32.data();
                            }
                            else if (dst.type == kTensorInt32)
                            {
                                dst.i32.assign(count, 0);
                                dst.data = dst.i32.data();
                            }
                            else if (dst.type == kTensorFloat16)
                            {
                                // Intermediate half tensors are not emitted by
                                // the bundled models; promote them.
                                dst.f32.assign(count, 0.0f);
                                dst.type = kTensorFloat32;
                                dst.data = dst.f32.data();
                            }
                            else if (dst.type == kTensorInt64)
                            {
                                // Allocate via f32 storage as 2 x int32 slots.
                                dst.i32.assign(count * 2, 0);
                                dst.data = dst.i32.data();
                            }
                        }
                    }

                    operators.clear();
                    if (subgraph->operators())
                    {
                        for (flatbuffers::uoffset_t i = 0; i < subgraph->operators()->size(); ++i)
                            operators.push_back(subgraph->operators()->Get(i));
                    }
                    inputs.clear();
                    if (subgraph->inputs())
                        for (flatbuffers::uoffset_t i = 0; i < subgraph->inputs()->size(); ++i)
                            inputs.push_back(subgraph->inputs()->Get(i));
                    outputs.clear();
                    if (subgraph->outputs())
                        for (flatbuffers::uoffset_t i = 0; i < subgraph->outputs()->size(); ++i)
                            outputs.push_back(subgraph->outputs()->Get(i));

                    loaded = true;
                    return true;
                }

                bool run(std::string *out_error)
                {
                    if (!loaded) return false;
                    const auto start = std::chrono::steady_clock::now();
                    for (size_t op_index = 0; op_index < operators.size(); ++op_index)
                    {
                        const tflite::Operator *op = operators[op_index];
                        if (!op || !model->operator_codes() ||
                            (size_t)op->opcode_index() >= model->operator_codes()->size())
                        {
                            fail("bad operator index");
                            break;
                        }
                        const tflite::OperatorCode *opcode = model->operator_codes()->Get(op->opcode_index());
                        const tflite::BuiltinOperator code =
                            (tflite::BuiltinOperator)effectiveBuiltinCode(opcode);
                        if (!runOperator(code, op, op_index))
                            break;
                    }
                    const auto end = std::chrono::steady_clock::now();
                    last_ms = std::chrono::duration<double, std::milli>(end - start).count();
                    if (!error.empty())
                    {
                        if (out_error) *out_error = error;
                        return false;
                    }
                    return true;
                }

                Tensor *opInput(const tflite::Operator *op, int index)
                {
                    if (!op->inputs() || index < 0 || (size_t)index >= op->inputs()->size()) return nullptr;
                    return tensor(op->inputs()->Get(index));
                }
                Tensor *opOutput(const tflite::Operator *op, int index)
                {
                    if (!op->outputs() || index < 0 || (size_t)index >= op->outputs()->size()) return nullptr;
                    return tensor(op->outputs()->Get(index));
                }
                float *outData(const tflite::Operator *op, int index = 0)
                {
                    Tensor *t = opOutput(op, index);
                    return t ? t->floats() : nullptr;
                }
                const float *inData(const tflite::Operator *op, int index = 0)
                {
                    Tensor *t = opInput(op, index);
                    return t ? t->floats() : nullptr;
                }

                bool require(bool condition, const tflite::Operator *op, size_t op_index, const char *what)
                {
                    if (condition) return true;
                    std::string name = op ? builtinName(effectiveBuiltinCode(
                                                    model->operator_codes()->Get(op->opcode_index())))
                                          : "?";
                    fail(std::string("op #") + std::to_string(op_index) + " " + name + ": " + what);
                    return false;
                }

                bool runOperator(tflite::BuiltinOperator code, const tflite::Operator *op, size_t op_index)
                {
                    switch (code)
                    {
                    case tflite::BuiltinOperator_DEQUANTIZE:
                    {
                        Tensor *src = opInput(op, 0);
                        Tensor *dst = opOutput(op, 0);
                        if (!src || !dst) return false;
                        const size_t count = dst->elementCount();
                        if (src->type == kTensorFloat32)
                        {
                            copyFloats(src->floats(), count, dst->floats());
                        }
                        else if (src->type == kTensorFloat16)
                        {
                            const uint16_t *in = reinterpret_cast<const uint16_t *>(src->data);
                            for (size_t i = 0; i < count; ++i) dst->f32[i] = halfToFloat(in[i]);
                        }
                        else if (src->type == kTensorInt8 || src->type == kTensorUInt8)
                        {
                            // Per-tensor quantisation only (the bundled models
                            // dequantise float16 weights exclusively).
                            const tflite::Tensor *ft = model->subgraphs()->Get(0)->tensors()->Get(op->inputs()->Get(0));
                            float scale = 1.0f;
                            int32_t zero = 0;
                            if (ft->quantization() && ft->quantization()->scale() && ft->quantization()->scale()->size() > 0)
                                scale = ft->quantization()->scale()->Get(0);
                            if (ft->quantization() && ft->quantization()->zero_point() && ft->quantization()->zero_point()->size() > 0)
                                zero = ft->quantization()->zero_point()->Get(0);
                            if (src->type == kTensorInt8)
                            {
                                const int8_t *in = static_cast<const int8_t *>(src->data);
                                for (size_t i = 0; i < count; ++i) dst->f32[i] = ((float)in[i] - (float)zero) * scale;
                            }
                            else
                            {
                                const uint8_t *in = static_cast<const uint8_t *>(src->data);
                                for (size_t i = 0; i < count; ++i) dst->f32[i] = ((float)in[i] - (float)zero) * scale;
                            }
                        }
                        else
                        {
                            return require(false, op, op_index, "unsupported input type");
                        }
                        return true;
                    }
                    case tflite::BuiltinOperator_CONV_2D:
                    {
                        Tensor *in = opInput(op, 0);
                        Tensor *filter = opInput(op, 1);
                        Tensor *bias = opInput(op, 2);
                        Tensor *out = opOutput(op, 0);
                        const tflite::Conv2DOptions *opt = op->builtin_options_as_Conv2DOptions();
                        if (!require(in && filter && out && opt, op, op_index, "missing tensors/options")) return false;
                        if (!require(in->shape.size() == 4 && filter->shape.size() == 4, op, op_index, "expected 4D NHWC")) return false;
                        const int in_h = in->dim(1), in_w = in->dim(2), in_c = in->dim(3);
                        const int oc = filter->dim(0), kh = filter->dim(1), kw = filter->dim(2);
                        if (!require(filter->dim(3) == in_c, op, op_index, "filter/input channel mismatch")) return false;
                        return require(conv2D(in->floats(), in_h, in_w, in_c, filter->floats(), oc, kh, kw,
                                              opt->stride_h(), opt->stride_w(), opt->dilation_h_factor(),
                                              opt->dilation_w_factor(), (Padding)opt->padding(),
                                              bias ? bias->floats() : nullptr,
                                              (Activation)opt->fused_activation_function(),
                                              out->floats(), scratch, threads, &error),
                                       op, op_index, error.empty() ? "conv failed" : error.c_str());
                    }
                    case tflite::BuiltinOperator_DEPTHWISE_CONV_2D:
                    {
                        Tensor *in = opInput(op, 0);
                        Tensor *filter = opInput(op, 1);
                        Tensor *bias = opInput(op, 2);
                        Tensor *out = opOutput(op, 0);
                        const tflite::DepthwiseConv2DOptions *opt = op->builtin_options_as_DepthwiseConv2DOptions();
                        if (!require(in && filter && out && opt, op, op_index, "missing tensors/options")) return false;
                        if (!require(in->shape.size() == 4 && filter->shape.size() == 4, op, op_index, "expected 4D NHWC")) return false;
                        const int in_h = in->dim(1), in_w = in->dim(2), in_c = in->dim(3);
                        const int kh = filter->dim(1), kw = filter->dim(2);
                        const int dm = opt->depth_multiplier() > 0 ? opt->depth_multiplier() : 1;
                        const int channels = filter->dim(3) / dm;
                        return require(depthwiseConv2D(in->floats(), in_h, in_w, in_c, filter->floats(), kh, kw, dm,
                                                       opt->stride_h(), opt->stride_w(), opt->dilation_h_factor(),
                                                       opt->dilation_w_factor(), (Padding)opt->padding(),
                                                       bias ? bias->floats() : nullptr,
                                                       (Activation)opt->fused_activation_function(),
                                                       out->floats(), threads, &error),
                                       op, op_index, error.empty() ? "depthwise conv failed" : error.c_str());
                    }
                    case tflite::BuiltinOperator_FULLY_CONNECTED:
                    {
                        Tensor *in = opInput(op, 0);
                        Tensor *filter = opInput(op, 1);
                        Tensor *bias = opInput(op, 2);
                        Tensor *out = opOutput(op, 0);
                        const tflite::FullyConnectedOptions *opt = op->builtin_options_as_FullyConnectedOptions();
                        if (!require(in && filter && out && opt, op, op_index, "missing tensors/options")) return false;
                        if (!require(filter->shape.size() == 2, op, op_index, "filter must be 2D")) return false;
                        const int out_features = filter->dim(0);
                        const int in_features = filter->dim(1);
                        const size_t in_count = in->elementCount();
                        if (!require(in_count % (size_t)in_features == 0, op, op_index, "feature mismatch")) return false;
                        const int batch = (int)(in_count / (size_t)in_features);
                        return require(fullyConnected(in->floats(), batch, in_features, filter->floats(), out_features,
                                                      bias ? bias->floats() : nullptr,
                                                      (Activation)opt->fused_activation_function(),
                                                      out->floats(), threads, &error),
                                       op, op_index, error.empty() ? "fc failed" : error.c_str());
                    }
                    case tflite::BuiltinOperator_ADD:
                    case tflite::BuiltinOperator_SUB:
                    case tflite::BuiltinOperator_MUL:
                    case tflite::BuiltinOperator_DIV:
                    case tflite::BuiltinOperator_MAXIMUM:
                    case tflite::BuiltinOperator_SQUARED_DIFFERENCE:
                    {
                        Tensor *a = opInput(op, 0);
                        Tensor *b = opInput(op, 1);
                        Tensor *out = opOutput(op, 0);
                        if (!require(a && b && out, op, op_index, "missing tensors")) return false;
                        BinaryOp bop = kBinaryAdd;
                        Activation activation = kActivationNone;
                        switch (code)
                        {
                        case tflite::BuiltinOperator_SUB:
                            bop = kBinarySub;
                            if (auto *o = op->builtin_options_as_SubOptions()) activation = (Activation)o->fused_activation_function();
                            break;
                        case tflite::BuiltinOperator_MUL:
                            bop = kBinaryMul;
                            if (auto *o = op->builtin_options_as_MulOptions()) activation = (Activation)o->fused_activation_function();
                            break;
                        case tflite::BuiltinOperator_DIV:
                            bop = kBinaryDiv;
                            if (auto *o = op->builtin_options_as_DivOptions()) activation = (Activation)o->fused_activation_function();
                            break;
                        case tflite::BuiltinOperator_MAXIMUM: bop = kBinaryMaximum; break;
                        case tflite::BuiltinOperator_SQUARED_DIFFERENCE: bop = kBinarySquaredDifference; break;
                        default:
                            bop = kBinaryAdd;
                            if (auto *o = op->builtin_options_as_AddOptions()) activation = (Activation)o->fused_activation_function();
                            break;
                        }
                        if (!require(binary(a->floats(), a->shape, b->floats(), b->shape, bop,
                                            out->floats(), out->shape),
                                     op, op_index, "broadcast failed"))
                            return false;
                        applyActivationArray(out->floats(), out->elementCount(), activation);
                        return true;
                    }
                    case tflite::BuiltinOperator_PRELU:
                    {
                        Tensor *in = opInput(op, 0);
                        Tensor *alpha = opInput(op, 1);
                        Tensor *out = opOutput(op, 0);
                        if (!require(in && alpha && out, op, op_index, "missing tensors")) return false;
                        const int channels = (int)alpha->elementCount();
                        return require(unary(in->floats(), in->elementCount(), kUnaryPrelu, alpha->floats(),
                                             channels, out->floats()),
                                       op, op_index, "prelu failed");
                    }
                    case tflite::BuiltinOperator_RELU:
                    case tflite::BuiltinOperator_LOGISTIC:
                    case tflite::BuiltinOperator_SQRT:
                    case tflite::BuiltinOperator_RSQRT:
                    case tflite::BuiltinOperator_NEG:
                    {
                        Tensor *in = opInput(op, 0);
                        Tensor *out = opOutput(op, 0);
                        if (!require(in && out, op, op_index, "missing tensors")) return false;
                        UnaryOp uop = kUnaryRelu;
                        switch (code)
                        {
                        case tflite::BuiltinOperator_LOGISTIC: uop = kUnaryLogistic; break;
                        case tflite::BuiltinOperator_SQRT: uop = kUnarySqrt; break;
                        case tflite::BuiltinOperator_RSQRT: uop = kUnaryRsqrt; break;
                        case tflite::BuiltinOperator_NEG: uop = kUnaryNeg; break;
                        default: uop = kUnaryRelu; break;
                        }
                        return require(unary(in->floats(), in->elementCount(), uop, nullptr, 0, out->floats()),
                                       op, op_index, "unary failed");
                    }
                    case tflite::BuiltinOperator_MAX_POOL_2D:
                    {
                        Tensor *in = opInput(op, 0);
                        Tensor *out = opOutput(op, 0);
                        const tflite::Pool2DOptions *opt = op->builtin_options_as_Pool2DOptions();
                        if (!require(in && out && opt, op, op_index, "missing tensors/options")) return false;
                        return require(maxPool2D(in->floats(), in->dim(1), in->dim(2), in->dim(3),
                                                 opt->filter_height(), opt->filter_width(),
                                                 opt->stride_h(), opt->stride_w(), (Padding)opt->padding(),
                                                 (Activation)opt->fused_activation_function(),
                                                 out->floats(), &error),
                                       op, op_index, "pool failed");
                    }
                    case tflite::BuiltinOperator_RESIZE_BILINEAR:
                    {
                        Tensor *in = opInput(op, 0);
                        Tensor *out = opOutput(op, 0);
                        const tflite::ResizeBilinearOptions *opt = op->builtin_options_as_ResizeBilinearOptions();
                        if (!require(in && out, op, op_index, "missing tensors")) return false;
                        return require(resizeBilinear(in->floats(), in->dim(1), in->dim(2), in->dim(3),
                                                      out->dim(1), out->dim(2),
                                                      opt ? opt->align_corners() : false,
                                                      opt ? opt->half_pixel_centers() : false,
                                                      out->floats()),
                                       op, op_index, "resize failed");
                    }
                    case tflite::BuiltinOperator_PAD:
                    {
                        Tensor *in = opInput(op, 0);
                        Tensor *paddings = opInput(op, 1);
                        Tensor *value = opInput(op, 2);
                        Tensor *out = opOutput(op, 0);
                        if (!require(in && paddings && out, op, op_index, "missing tensors")) return false;
                        const std::vector<int32_t> pads = readIntTensor(*paddings);
                        const float pad_value = value ? (value->floats() ? value->floats()[0] : 0.0f) : 0.0f;
                        return require(pad(in->floats(), in->shape, pads, pad_value, out->floats(), out->shape),
                                       op, op_index, "pad failed");
                    }
                    case tflite::BuiltinOperator_RESHAPE:
                    {
                        Tensor *in = opInput(op, 0);
                        Tensor *shape_tensor = opInput(op, 1);
                        Tensor *out = opOutput(op, 0);
                        if (!require(in && out, op, op_index, "missing tensors")) return false;
                        std::vector<int32_t> requested;
                        if (shape_tensor)
                            requested = readIntTensor(*shape_tensor);
                        else if (const tflite::ReshapeOptions *opt = op->builtin_options_as_ReshapeOptions())
                        {
                            if (opt->new_shape())
                                for (flatbuffers::uoffset_t i = 0; i < opt->new_shape()->size(); ++i)
                                    requested.push_back(opt->new_shape()->Get(i));
                        }
                        if (requested.empty()) requested = out->shape;
                        const size_t in_count = in->elementCount();
                        if (std::find(requested.begin(), requested.end(), -1) != requested.end())
                        {
                            int known = 1;
                            for (int32_t d : requested)
                                if (d > 0) known *= d;
                            for (int32_t &d : requested)
                                if (d == -1) d = (int32_t)(in_count / (size_t)std::max(1, known));
                        }
                        if (!require(elementCount(requested) == in_count, op, op_index, "reshape size mismatch"))
                            return false;
                        copyFloats(in->floats(), in_count, out->floats());
                        return true;
                    }
                    case tflite::BuiltinOperator_CONCATENATION:
                    {
                        const tflite::ConcatenationOptions *opt = op->builtin_options_as_ConcatenationOptions();
                        Tensor *out = opOutput(op, 0);
                        if (!require(opt && out, op, op_index, "missing options")) return false;
                        std::vector<const float *> inputs;
                        std::vector<std::vector<int32_t>> shapes;
                        for (int i = 0; i < (int)op->inputs()->size(); ++i)
                        {
                            Tensor *t = opInput(op, i);
                            if (!t) return require(false, op, op_index, "missing concat input");
                            inputs.push_back(t->floats());
                            shapes.push_back(t->shape);
                        }
                        return require(concatenate(inputs, shapes, opt->axis(), out->floats(), out->shape),
                                       op, op_index, "concat failed");
                    }
                    case tflite::BuiltinOperator_STRIDED_SLICE:
                    {
                        Tensor *in = opInput(op, 0);
                        Tensor *begin = opInput(op, 1);
                        Tensor *end = opInput(op, 2);
                        Tensor *strides = opInput(op, 3);
                        Tensor *out = opOutput(op, 0);
                        const tflite::StridedSliceOptions *opt = op->builtin_options_as_StridedSliceOptions();
                        if (!require(in && begin && end && strides && out, op, op_index, "missing tensors")) return false;
                        return require(stridedSlice(in->floats(), in->shape, readIntTensor(*begin),
                                                    readIntTensor(*end), readIntTensor(*strides),
                                                    opt ? opt->begin_mask() : 0, opt ? opt->end_mask() : 0,
                                                    opt ? opt->ellipsis_mask() : 0, opt ? opt->new_axis_mask() : 0,
                                                    opt ? opt->shrink_axis_mask() : 0,
                                                    out->floats(), out->shape, &error),
                                       op, op_index, error.empty() ? "slice failed" : error.c_str());
                    }
                    case tflite::BuiltinOperator_TRANSPOSE:
                    {
                        Tensor *in = opInput(op, 0);
                        Tensor *perm_t = opInput(op, 1);
                        Tensor *out = opOutput(op, 0);
                        if (!require(in && perm_t && out, op, op_index, "missing tensors")) return false;
                        return require(transpose(in->floats(), in->shape, readIntTensor(*perm_t),
                                                 out->floats(), out->shape),
                                       op, op_index, "transpose failed");
                    }
                    case tflite::BuiltinOperator_MEAN:
                    case tflite::BuiltinOperator_SUM:
                    case tflite::BuiltinOperator_REDUCE_MAX:
                    case tflite::BuiltinOperator_REDUCE_MIN:
                    {
                        Tensor *in = opInput(op, 0);
                        Tensor *axes_t = opInput(op, 1);
                        Tensor *out = opOutput(op, 0);
                        const tflite::ReducerOptions *opt = op->builtin_options_as_ReducerOptions();
                        if (!require(in && axes_t && out, op, op_index, "missing tensors")) return false;
                        ReduceOp rop = kReduceMean;
                        if (code == tflite::BuiltinOperator_SUM) rop = kReduceSum;
                        else if (code == tflite::BuiltinOperator_REDUCE_MAX) rop = kReduceMax;
                        else if (code == tflite::BuiltinOperator_REDUCE_MIN) rop = kReduceMin;
                        return require(reduce(in->floats(), in->shape, readIntTensor(*axes_t),
                                              opt ? opt->keep_dims() : false, rop, out->floats(), out->shape),
                                       op, op_index, "reduce failed");
                    }
                    case tflite::BuiltinOperator_GATHER:
                    {
                        Tensor *in = opInput(op, 0);
                        Tensor *indices = opInput(op, 1);
                        Tensor *out = opOutput(op, 0);
                        const tflite::GatherOptions *opt = op->builtin_options_as_GatherOptions();
                        if (!require(in && indices && out && opt, op, op_index, "missing tensors/options")) return false;
                        const std::vector<int32_t> idx = readIntTensor(*indices);
                        return require(gather(in->floats(), in->shape, idx.data(), (int)idx.size(),
                                              opt->axis(), out->floats(), out->shape),
                                       op, op_index, "gather failed");
                    }
                    case tflite::BuiltinOperator_UNPACK:
                    {
                        Tensor *in = opInput(op, 0);
                        const tflite::UnpackOptions *opt = op->builtin_options_as_UnpackOptions();
                        if (!require(in && opt, op, op_index, "missing tensors/options")) return false;
                        const int axis = opt->axis();
                        const int num = opt->num();
                        for (int i = 0; i < num; ++i)
                        {
                            Tensor *out = opOutput(op, i);
                            if (!require(out != nullptr, op, op_index, "missing unpack output")) return false;
                            if (!unpackOne(in->floats(), in->shape, axis, i, out->floats(), out->elementCount()))
                                return require(false, op, op_index, "unpack failed");
                        }
                        return true;
                    }
                    case tflite::BuiltinOperator_SOFTMAX:
                    {
                        Tensor *in = opInput(op, 0);
                        Tensor *out = opOutput(op, 0);
                        const tflite::SoftmaxOptions *opt = op->builtin_options_as_SoftmaxOptions();
                        if (!require(in && out, op, op_index, "missing tensors")) return false;
                        const int depth = in->shape.empty() ? 1 : in->dim((int)in->shape.size() - 1);
                        const int outer = depth > 0 ? (int)(in->elementCount() / (size_t)depth) : 0;
                        return require(softmax(in->floats(), outer, depth, opt ? opt->beta() : 1.0f, out->floats()),
                                       op, op_index, "softmax failed");
                    }
                    default:
                        return require(false, op, op_index, "unsupported operator");
                    }
                }
            };

            Interpreter::Interpreter() : impl_(new Impl()) {}

            Interpreter::~Interpreter() = default;

            bool Interpreter::loadFromFile(const std::string &path, std::string *error)
            {
                std::ifstream file(path, std::ios::binary | std::ios::ate);
                if (!file)
                {
                    impl_->fail("cannot open model: " + path);
                    if (error) *error = impl_->error;
                    return false;
                }
                const std::streamsize size = file.tellg();
                file.seekg(0, std::ios::beg);
                std::vector<uint8_t> data((size_t)size);
                if (!file.read(reinterpret_cast<char *>(data.data()), size))
                {
                    impl_->fail("cannot read model: " + path);
                    if (error) *error = impl_->error;
                    return false;
                }
                return loadFromMemory(std::move(data), error);
            }

            bool Interpreter::loadFromMemory(std::vector<uint8_t> model_data, std::string *error)
            {
                impl_->error.clear();
                impl_->loaded = false;
                impl_->file = std::move(model_data);
                impl_->model = tflite::GetModel(impl_->file.data());
                if (!impl_->model)
                {
                    impl_->fail("invalid flatbuffer");
                    if (error) *error = impl_->error;
                    return false;
                }
                if (!impl_->load(error))
                {
                    if (error) *error = impl_->error;
                    return false;
                }
                return true;
            }

            bool Interpreter::loaded() const { return impl_->loaded; }

            bool Interpreter::run(std::string *error)
            {
                impl_->error.clear();
                return impl_->run(error);
            }

            int Interpreter::inputCount() const { return (int)impl_->inputs.size(); }
            int Interpreter::outputCount() const { return (int)impl_->outputs.size(); }

            Tensor *Interpreter::inputTensor(int index)
            {
                if (index < 0 || index >= (int)impl_->inputs.size()) return nullptr;
                return impl_->tensor(impl_->inputs[(size_t)index]);
            }

            Tensor *Interpreter::outputTensor(int index)
            {
                if (index < 0 || index >= (int)impl_->outputs.size()) return nullptr;
                return impl_->tensor(impl_->outputs[(size_t)index]);
            }

            const Tensor *Interpreter::inputTensor(int index) const
            {
                return const_cast<Interpreter *>(this)->inputTensor(index);
            }

            const Tensor *Interpreter::outputTensor(int index) const
            {
                return const_cast<Interpreter *>(this)->outputTensor(index);
            }

            const std::string &Interpreter::lastError() const { return impl_->error; }
            double Interpreter::lastRunMilliseconds() const { return impl_->last_ms; }

            void Interpreter::setThreadCount(int count)
            {
                impl_->threads = std::max(1, std::min(count, 8));
            }

            int Interpreter::threadCount() const { return impl_->threads; }

            const char *Interpreter::operatorName(int32_t builtin_code)
            {
                return builtinName(builtin_code);
            }

            int Interpreter::operatorCount() const { return (int)impl_->operators.size(); }

        } // namespace ML
    } // namespace Vision
} // namespace Genesis
