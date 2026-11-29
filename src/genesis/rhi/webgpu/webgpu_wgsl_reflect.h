/*
 * Genesis Render - Lightweight reflection for the subset of WGSL emitted by
 * naga from the engine's SPIR-V.
 *
 * We deliberately do not pull in a full WGSL parser.  Every module-scope
 * resource naga emits carries `@group(g) @binding(b)` directly before a
 * `var<...> name : T;` declaration, possibly split across lines and with
 * extra attributes (e.g. @access).  Scanning those declarations is enough to
 * recover the exact binding table and resource kind the pipeline layout and
 * bind groups must match.
 *
 * Binding-number note: the WGSL is produced from the SPIR-V after the same
 * combined-sampler split pass the native backend uses, so a combined sampler
 * at texture binding N has its sampler at N + WEBGPU_SAMPLER_BINDING_SHIFT.
 * naga renames sampler variables to generic `global_k`, so texture/sampler
 * pairing is recovered from those binding numbers rather than variable names.
 */
#ifndef __GENESIS_WEBGPU_WGSL_REFLECT_H__
#define __GENESIS_WEBGPU_WGSL_REFLECT_H__

#include <cstdint>
#include <string>
#include <vector>

namespace Genesis
{
    namespace RHI
    {
        enum class WgslResourceKind : uint8_t
        {
            Unknown = 0,
            UniformBuffer,
            StorageBuffer,
            Texture,
            Sampler,
            StorageTexture,
        };

        struct WgslBindingInfo
        {
            uint32_t group = 0;
            uint32_t binding = 0;
            WgslResourceKind kind = WgslResourceKind::Unknown;
            std::string name;        // WGSL variable name (textures keep GLSL names)
            std::string address_space; // uniform | storage | "" (plain texture/sampler)
            std::string type_expr;   // e.g. texture_2d<f32>, sampler, array<Material>
            bool read_only = false;  // storage buffer / texture is read-only
        };

        // Returns every `@group @binding` resource declaration in source order.
        // Never throws; malformed input simply yields fewer entries.
        std::vector<WgslBindingInfo> parseWgslBindings(const std::string &wgsl);

        // Human-readable kind name (diagnostics).
        const char *wgslKindName(WgslResourceKind k);

    } // namespace RHI
} // namespace Genesis

#endif // __GENESIS_WEBGPU_WGSL_REFLECT_H__
