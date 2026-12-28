/*
 * Genesis Render - material system.
 *
 * A Material is a live, editable object (UI inspector, Lua via RTTI, C++):
 *
 *   parameters  : base colour, emissive colour + strength, metallic,
 *                 roughness, normal scale, occlusion strength, alpha cutoff,
 *                 uv scale / offset
 *   textures    : five base slots (base colour, metallic-roughness, normal,
 *                 occlusion, emissive).  A slot references either an image
 *                 file (through the texture cache) or a RenderTexture, and
 *                 can be toggled without losing the reference
 *   render state: shading model (renderer default / Cook-Torrance /
 *                 Blinn-Phong / unlit), blend mode (opaque / masked /
 *                 transparent / additive), cull mode, depth test / write
 *
 * GPU side, parameters are uploaded every frame into the transient uniform
 * ring (so edits are visible on the very next frame and never race a frame
 * in flight) and the descriptor set (set 1) is rebuilt only when a texture
 * reference changes; the previous set is released through the frame
 * allocator.
 */
#ifndef __GENESIS_MATERIAL_HPP__
#define __GENESIS_MATERIAL_HPP__

#include "foundation_layer/math/math.hpp"
#include "renderer/render_texture.hpp"
#include "renderer/render_ubo.hpp"
#include "renderer/transparent_overdraw.hpp"
#include "rhi/rhi.hpp"

#include <cstdint>
#include <vector>
#include <memory>
#include <string>

namespace Genesis
{
    namespace Render
    {
        class RenderScene;
        struct MaterialProgram;

        struct GpuTexture
        {
            RHI::RHITexture *texture = nullptr;
            RHI::RHISampler *sampler = nullptr;
            std::string key;
            uint32_t width = 0, height = 0;
            bool srgb = false;
            bool owns = true;
            const char *ktx_codec = nullptr; // static codec name, when backed by KTX2
            std::shared_ptr<class VirtualTexture> pages;
            TextureAlphaHull alpha_hull;
            bool valid() const { return texture != nullptr; }
        };

        enum class MaterialShading : uint32_t
        {
            Default = 0, // follow RenderSettings::shading_mode
            CookTorrance = 1, // Lit (metallic-roughness Cook-Torrance)
            BlinnPhong = 2,
            Unlit = 3,
            Subsurface = 4,   // skin/wax: wrap diffuse + back-scatter
            Cloth = 5,        // fabric: Charlie sheen + soft diffuse
            SurfaceFx = 6,    // transparent, unlit mesh effects
        };

        enum class MaterialBlend : uint32_t
        {
            Opaque = 0,
            Masked = 1,      // alpha test against alpha_cutoff
            Transparent = 2, // sorted back to front, alpha blended
            Additive = 3,
        };

        enum class MaterialCull : uint32_t
        {
            Back = 0,
            Front = 1,
            None = 2,
        };

        enum class TextureSlot : uint32_t
        {
            BaseColor = 0,
            MetallicRoughness = 1,
            Normal = 2,
            Occlusion = 3,
            Emissive = 4,
            Surface = 5, // coat R, coat roughness G, transmission B, thickness A
            Sheen = 6,   // sRGB tint, roughness A
            CoatNormal = 7,
            Anisotropy = 8,
            Count = 9,
        };
        const char *textureSlotName(TextureSlot slot);
        bool textureSlotFromName(const std::string &name, TextureSlot &out);
        const char *materialShadingName(MaterialShading s);
        const char *materialBlendName(MaterialBlend b);
        const char *materialCullName(MaterialCull c);

        struct SurfaceFx
        {
            float distortion = 0.f;       // fraction of target height
            float dissolve = 0.f;         // zero intact, one gone
            float edge_width = .06f;
            Math::Color edge_color{.15f, .85f, 1.f, 1.f};
            float fresnel = 0.f;
            float fresnel_power = 3.f;
            float depth_fade = 0.f;       // view-space distance in world units
            float noise_scale = 4.f;      // cells per local unit
            float flow_speed = 0.f;       // noise cells per second
            bool layer = false;           // opt in without replacing the base shading model
            float strength = 1.f;
            float duration = 1.f;
            bool loop = false;
            struct Key { float time, value; };
            static constexpr size_t max_keys = 16;
            std::vector<Key> curve;       // normalized time / strength, empty = constant
            float sample(float seconds) const;
        };

        class Material
        {
        public:
            explicit Material(const std::string &material_name = "material") : name(material_name) {}

            std::string name;

            // ---- parameters -------------------------------------------
            Math::Color base_color = Math::Color(1.0f, 1.0f, 1.0f, 1.0f);
            Math::Color emissive = Math::Color(0.0f, 0.0f, 0.0f, 1.0f);
            float emissive_strength = 1.0f;
            float metallic = 0.0f;
            float roughness = 0.5f;
            float normal_scale = 1.0f;
            float occlusion_strength = 1.0f;
            // Physical extension lobes (Filament-style material models).
            // Subsurface: wrap/back-scatter strength 0..1 + tint/thickness.
            float subsurface = 0.0f;
            Math::Color subsurface_color = Math::Color(1.0f, 0.45f, 0.35f, 1.0f);
            // Cloth: Charlie sheen strength 0..1, lobe roughness and tint.
            float sheen = 0.0f;
            float sheen_roughness = 0.6f;
            Math::Color sheen_color = Math::Color(0.9f, 0.88f, 0.85f, 1.0f);
            // Lit surface. Rotation in radians, transmission thickness in world units.
            float clearcoat = 0.0f;
            float clearcoat_roughness = 0.0f;
            float transmission = 0.0f;
            float ior = 1.5f;
            float anisotropy = 0.0f;
            float anisotropy_rotation = 0.0f;
            float transmission_thickness = 0.0f;
            float coat_normal_scale = 1.f;
            Math::Color attenuation_color{1, 1, 1, 1};
            float attenuation_distance = 0.f;
            uint32_t extension_uv1 = 0;
            // Subsurface scattering uses a separate optical thickness.
            float thickness = 1.0f;
            float alpha_cutoff = 0.5f;
            SurfaceFx fx;
            Math::Vec2 uv_scale = Math::Vec2(1.0f, 1.0f);
            Math::Vec2 uv_offset = Math::Vec2(0.0f, 0.0f);

            // ---- render state -----------------------------------------
            MaterialShading shading = MaterialShading::Default;
            MaterialBlend blend = MaterialBlend::Opaque;
            MaterialCull cull = MaterialCull::Back;
            bool double_sided = false; // disables culling and flips back-facing normals
            bool depth_test = true;
            bool depth_write = true;

            // ---- textures ---------------------------------------------
            struct Slot
            {
                GpuTexture texture;           // resolved texture (file) - may be empty
                std::string source;           // file path, or "rt:<name>" for render textures
                RenderTexturePtr render_texture;
                bool enabled = true;
                uint32_t rt_generation = 0;
            };
            Slot slots[(size_t)TextureSlot::Count];

            // Assigns an image file (resolved through the owning scene's
            // texture cache).  An empty path clears the slot.
            bool setTexture(TextureSlot slot, const std::string &path);
            // Assigns a render texture.  Colour slots receive a v-flipped uv
            // transform so the rendered image appears upright on meshes.
            void setRenderTexture(TextureSlot slot, const RenderTexturePtr &rt);
            void clearTexture(TextureSlot slot);
            void setTextureEnabled(TextureSlot slot, bool enabled);
            bool hasTexture(TextureSlot slot) const;
            VirtualTexture *virtualBaseColor() const
            {
                const auto &s = slots[(size_t)TextureSlot::BaseColor];
                return s.enabled ? s.texture.pages.get() : nullptr;
            }
            std::string textureSource(TextureSlot slot) const { return slots[(size_t)slot].source; }

            // ---- queries ----------------------------------------------
            MaterialShading effectiveShading(ShadingMode fallback) const
            {
                if (shading != MaterialShading::Default) return shading;
                return fallback == ShadingMode::Unlit ? MaterialShading::Unlit :
                       fallback == ShadingMode::BlinnPhong ? MaterialShading::BlinnPhong : MaterialShading::CookTorrance;
            }
            // Layout and batching queries without a pass stay conservative for
            // inherited materials. Draw state always supplies the pass default.
            bool isLit(ShadingMode fallback = ShadingMode::CookTorrance) const
            {
                const auto model = effectiveShading(fallback);
                return model == MaterialShading::CookTorrance || model == MaterialShading::BlinnPhong;
            }
            void setGraph(std::shared_ptr<const MaterialProgram> program);
            const std::shared_ptr<const MaterialProgram> &graph() const { return graph_; }
            bool usesGraph() const { return graph_active_ && (isLit() || shading == MaterialShading::Unlit); }
            bool usesSurfaceLayer() const
            {
                return fx.layer && shading != MaterialShading::SurfaceFx &&
                       (fx.dissolve > 0.f || fx.fresnel > 0.f || fx.distortion > 0.f || fx.depth_fade > 0.f);
            }
            bool usesSurfaceFx() const { return shading == MaterialShading::SurfaceFx || usesSurfaceLayer(); }
            bool usesPhysicalLayout() const { return usesGraph() || usesPhysicalMaps() || usesSurfaceLayer(); }
            bool usesPhysicalMaps() const
            {
                return isLit() && (sheen > 0.f || attenuation_distance > 0.f ||
                    hasTexture(TextureSlot::Surface) || hasTexture(TextureSlot::Sheen) ||
                    hasTexture(TextureSlot::CoatNormal) || hasTexture(TextureSlot::Anisotropy));
            }
            bool hasAdvancedLobes(ShadingMode fallback = ShadingMode::CookTorrance) const
            {
                return isLit(fallback) && (clearcoat > 0.f || anisotropy > 0.f || ior != 1.5f || transmits(fallback));
            }
            const char *opaqueFragment(ShadingMode fallback = ShadingMode::CookTorrance, bool compact = false) const
            {
                if (hasAdvancedLobes(fallback)) return "scene/pbr_advanced.frag";
                if (virtualBaseColor()) return "scene/pbr_virtual.frag";
                return compact ? "scene/pbr_mesh_low.frag" : "scene/pbr_mesh.frag";
            }
            bool transmits(ShadingMode fallback = ShadingMode::CookTorrance) const
            {
                return transmission > 0.f && isLit(fallback) && blend != MaterialBlend::Additive &&
                       (metallic < 1.f || graph_writes_metallic_ || hasTexture(TextureSlot::MetallicRoughness));
            }
            bool isTransparent(ShadingMode fallback = ShadingMode::CookTorrance) const
            {
                return shading == MaterialShading::SurfaceFx || blend == MaterialBlend::Transparent ||
                       blend == MaterialBlend::Additive || transmits(fallback) ||
                       (usesSurfaceLayer() && (fx.distortion > 0.f || fx.depth_fade > 0.f));
            }
            RHI::CullMode rhiCull() const
            {
                if (double_sided || cull == MaterialCull::None) return RHI::CullMode::None;
                return cull == MaterialCull::Front ? RHI::CullMode::Front : RHI::CullMode::Back;
            }
            MaterialUBO buildUBO(ShadingMode renderer_default) const;
            // Copies every parameter, texture reference and render state.
            void copyFrom(const Material &other);

            // ---- renderer bookkeeping ---------------------------------
            RenderScene *owner = nullptr;
            int32_t index = -1;                         // position in the scene library
            RHI::RHIDescriptorSet *descriptor_set = nullptr;
            uint64_t texture_revision = 1;              // bumped when a slot changes
            uint64_t bound_revision = 0;
            std::weak_ptr<RenderTexture> bound_background;
            uint32_t background_generation = 0;
            bool has_graph_binding = false;
            bool has_physical_binding = false;
            bool has_background_binding = false;                // revision the set was built for
            uint64_t ubo_frame = ~0ull;                 // frame stamp of the cached UBO slice
            uint32_t ubo_offset = 0;                    // dynamic offset of that slice
            uint64_t revision = 1;                      // bumped by any edit through the API

            void touch() { ++revision; }

        private:
            std::shared_ptr<const MaterialProgram> graph_;
            bool graph_active_ = false;
            bool graph_writes_metallic_ = false;
        };

        using MaterialPtr = std::shared_ptr<Material>;

    } // namespace Render
} // namespace Genesis

#endif /* __GENESIS_MATERIAL_HPP__ */
