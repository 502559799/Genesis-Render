/*
 * Genesis Render - WebGPU backend: SPIR-V combined image sampler splitter.
 *
 * wgpu-native v29's naga SPIR-V front-end rejects the classic Vulkan GLSL
 * combined-sampler lowering:
 *
 *     %14 = OpLoad %OpTypeSampledImage %u_tex
 *          OpImageSampleImplicitLod %v4 %14 %uv
 *
 * with "invalid id %14".  naga expects separate image and sampler variables
 * joined through OpSampledImage (the form emitted for `texture2D`/`sampler`
 * GLSL or WGSL).
 *
 * This pass performs a small, self-contained binary rewrite:
 *
 *   - the original combined variable keeps its set/binding N and is
 *     retyped from "pointer to OpTypeSampledImage" to "pointer to
 *     OpTypeImage" (the pointer type's pointee id is patched in place);
 *   - one new sampler variable is added per combined texture at the same
 *     set and binding N + WEBGPU_SAMPLER_BINDING_SHIFT (32);
 *   - every `OpLoad` of an OpTypeSampledImage value is expanded into
 *     image-load + sampler-load + OpSampledImage reusing the original
 *     result id, so all downstream image instructions stay valid.
 *
 * The matching bind group layout therefore contains TWO entries per
 * RHI CombinedImageSampler: texture at N and sampler at N+shift.
 */
#ifndef __GENESIS_WEBGPU_SPIRV_HPP__
#define __GENESIS_WEBGPU_SPIRV_HPP__

#include <cstddef>
#include <cstdint>
#include <vector>

namespace Genesis
{
    namespace RHI
    {
        // Sampler binding = combined texture binding + this shift.  Engine
        // bindings never exceed single digits, and WebGPU requires binding
        // indices below maxBindingsPerBindGroup (>= 640 on conformant devices).
        static constexpr uint32_t WEBGPU_SAMPLER_BINDING_SHIFT = 32;

        struct WebGpuImageBindingInfo
        {
            uint32_t set = 0;
            uint32_t binding = 0;
            // Mirrors SpvDim: 1=2D, 2=3D, 3=Cube (0=1D, 4=Rect, 5=Buffer...).
            uint32_t dim = 1;
            bool arrayed = false;
            bool multisampled = false;
            // 0 = non-depth image, 1 = depth (shadow/dref) image.
            uint32_t depth = 0;
            // Scalar kind of the sampled type: 0 float, 1 signed int, 2 unsigned int.
            uint32_t scalar_kind = 0;
        };

        struct WebGpuSpirvResult
        {
            // Rewritten SPIR-V words (or a copy of the input when no combined
            // samplers were found).
            std::vector<uint32_t> words;
            // Reflection for every combined image variable.
            std::vector<WebGpuImageBindingInfo> images;
            bool changed = false;
        };

        // Rewrites `code_words` (length `word_count` 32-bit words).  Never
        // throws; on a parse problem it returns a copy of the original binary
        // so module creation fails with the upstream diagnostic instead of
        // corrupting memory.
        WebGpuSpirvResult webgpuSplitCombinedSamplers(const uint32_t *code_words, size_t word_count);

        // WebGPU clip-space Y points up while Vulkan's points down.  The
        // renderer's 2D / orientation math targets the Vulkan convention
        // (NDC y=-1 -> texture row 0), so vertex modules get a gl_Position.y
        // negation to make the WebGPU rasteriser behave like Vulkan.  Operates
        // on a vertex-stage SPIR-V binary (typically after sampler splitting).
        // Returns an empty vector on parse failure (caller keeps original).
        std::vector<uint32_t> webgpuFlipClipY(const uint32_t *code_words, size_t word_count);

    } // namespace RHI
} // namespace Genesis

#endif // __GENESIS_WEBGPU_SPIRV_HPP__
