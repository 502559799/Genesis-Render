/*
 * Genesis Render - self contained TFLite (flatbuffer) inference subset.
 *
 * The vision module ships the pretrained MediaPipe task models.  Instead of
 * dragging a full TensorFlow Lite build (Bazel, XNNPACK, ...) into the engine
 * we implement the small, fixed operator set those models use.  This keeps the
 * engine buildable with a plain C++17 toolchain on macOS / Linux and, on
 * Apple platforms, maps the convolution matrix products onto Accelerate.
 *
 * Supported operators (all operators used by the bundled MediaPipe models):
 *   CONV_2D, DEPTHWISE_CONV_2D, FULLY_CONNECTED, ADD, SUB, MUL, DIV, MAXIMUM,
 *   SQUARED_DIFFERENCE, NEG, PRELU, RELU, LOGISTIC, SQRT, RSQRT, MEAN, SUM,
 *   REDUCE_MAX, REDUCE_MIN, PAD, RESHAPE, CONCATENATION, STRIDED_SLICE,
 *   TRANSPOSE, GATHER, UNPACK, MAX_POOL_2D, RESIZE_BILINEAR, SOFTMAX,
 *   DEQUANTIZE.
 *
 * Tensors are float32 (the MediaPipe task models store float16 weights which
 * are dequantised once at load time).  Models are immutable after loading and
 * one Interpreter instance is not thread safe; the vision engine owns one
 * instance per model and runs inference on its own worker thread.
 */
#ifndef __GENESIS_VISION_TFLITE_MODEL_HPP__
#define __GENESIS_VISION_TFLITE_MODEL_HPP__

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Genesis
{
    namespace Vision
    {
        namespace ML
        {
            // TFLite TensorType values (schema.fbs).
            enum TensorType : int32_t
            {
                kTensorFloat32 = 0,
                kTensorFloat16 = 1,
                kTensorInt32 = 2,
                kTensorUInt8 = 3,
                kTensorInt64 = 4,
                kTensorString = 5,
                kTensorBool = 6,
                kTensorInt16 = 7,
                kTensorComplex64 = 8,
                kTensorInt8 = 9,
                kTensorFloat64 = 10,
            };

            struct Tensor
            {
                std::vector<int32_t> shape;
                int32_t type = kTensorFloat32;
                // Constant data.  Points either into the loaded model buffer or
                // into `f32` when a float16 constant was dequantised at load.
                const void *data = nullptr;
                size_t data_bytes = 0;
                bool is_constant = false;

                // Backing storage for mutable tensors and dequantised constants.
                std::vector<float> f32;
                std::vector<int32_t> i32;

                size_t elementCount() const;
                int32_t dim(int index) const; // supports negative indices
                const float *floats() const;
                // Mutable view.  For immutable model constants this returns a
                // pointer into the loaded flatbuffer (callers never write to
                // constant tensors).
                float *floats();
                const int32_t *ints() const;
            };

            class Interpreter
            {
            public:
                Interpreter();
                ~Interpreter();

                Interpreter(const Interpreter &) = delete;
                Interpreter &operator=(const Interpreter &) = delete;

                // Loads a .tflite flatbuffer.  The file contents are kept alive
                // for the lifetime of the interpreter.
                bool loadFromFile(const std::string &path, std::string *error = nullptr);
                bool loadFromMemory(std::vector<uint8_t> model_data, std::string *error = nullptr);
                bool loaded() const;

                // Executes the model.  Input tensors must have been filled with
                // inputTensor(i)->floats() before calling run().
                bool run(std::string *error = nullptr);

                int inputCount() const;
                int outputCount() const;
                Tensor *inputTensor(int index = 0);
                Tensor *outputTensor(int index = 0);
                const Tensor *inputTensor(int index = 0) const;
                const Tensor *outputTensor(int index = 0) const;

                const std::string &lastError() const;
                double lastRunMilliseconds() const;

                // Optional hint for the fallback GEMM (0 = auto).  Ignored when
                // an external BLAS is used.
                void setThreadCount(int count);
                int threadCount() const;

                // Human readable operator name, used by diagnostics/tests.
                static const char *operatorName(int32_t builtin_code);
                // Number of operators (diagnostics).
                int operatorCount() const;

            private:
                struct Impl;
                std::unique_ptr<Impl> impl_;
            };

        } // namespace ML
    } // namespace Vision
} // namespace Genesis

#endif /* __GENESIS_VISION_TFLITE_MODEL_HPP__ */
