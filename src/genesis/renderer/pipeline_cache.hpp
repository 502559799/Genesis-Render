/*
 * Genesis Render - graphics pipeline cache.
 *
 * Pipelines are baked against the formats of the target they draw into
 * (Vulkan render pass compatibility, Metal attachment formats), and the
 * CommandBuffer can draw into any user render texture, so pipelines are
 * created lazily from a compact key and cached for the lifetime of the
 * renderer.
 */
#ifndef __GENESIS_PIPELINE_CACHE_HPP__
#define __GENESIS_PIPELINE_CACHE_HPP__

#include "rhi/rhi.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>

namespace Genesis
{
    namespace Render
    {
        enum class VertexLayoutKind : uint8_t
        {
            Mesh = 0,             // resource/Vertex (88 bytes)
            Fullscreen = 1,       // vec2 position + vec2 uv
            Line = 2,             // vec3 position + vec4 colour
            Batch = 3,            // BatchVertex (68 bytes)
            ImGui = 4,            // ImDrawVert (20 bytes)
            MeshPositionOnly = 5, // resource/Vertex stride (88 bytes), location 0 position only
            MeshletEmu = 6,       // MeshletEmuVertex (104 bytes: PBR + bounds/cone/meta)
            Particle = 7,         // LiveParticle instance in scene/particle_sim.comp
            GaussianSplat = 8,    // ProjectedSplat instance
        };

        enum class BlendPreset : uint8_t
        {
            Opaque = 0,
            Alpha = 1,         // src.a, 1-src.a
            Additive = 2,      // one, one (colour); alpha keeps destination
            Premultiplied = 3, // one, 1-src.a
            HalfResAlpha = 4,     // rgb: src.a, 1-src.a; a: 0, 1-src.a (transmittance)
            HalfResComposite = 5, // rgb: 1, src.a; a: 0, 1 (composite transmittance buffer)
        };

        struct PipelineKey
        {
            const char *vertex_shader = nullptr;
            const char *fragment_shader = nullptr;
            const RHI::ResourceLayoutDesc *layout = nullptr; // owned by the renderer
            VertexLayoutKind vertex_layout = VertexLayoutKind::Mesh;
            RHI::PrimitiveTopology topology = RHI::PrimitiveTopology::TriangleList;
            RHI::CullMode cull = RHI::CullMode::Back;
            RHI::PolygonMode polygon = RHI::PolygonMode::Fill;
            bool depth_test = true;
            bool depth_write = true;
            RHI::CompareOp depth_compare = RHI::CompareOp::LessOrEqual;
            BlendPreset blend = BlendPreset::Opaque;
            RHI::PixelFormat color_format = RHI::PixelFormat::RGBA16_SFLOAT;
            RHI::PixelFormat depth_format = RHI::PixelFormat::Undefined;

            PipelineKey canonical() const;
            static PipelineKey fullscreen(const char *fragment, const RHI::RHIResourceLayout *layout,
                                          RHI::PixelFormat color, RHI::PixelFormat depth = RHI::PixelFormat::Undefined,
                                          bool depth_test = false);
            uint64_t hash() const;
            bool operator==(const PipelineKey &o) const;
        };

        struct PipelineKeyHasher
        {
            size_t operator()(const PipelineKey &k) const { return (size_t)k.hash(); }
        };

        struct PipelineCounts
        {
            uint64_t hits = 0, created = 0, failed = 0;
            double create_ms = 0;

            PipelineCounts operator-(const PipelineCounts &old) const
            {
                return {hits - old.hits, created - old.created, failed - old.failed, create_ms - old.create_ms};
            }
        };

        class PipelineCache
        {
        public:
            void initialize(RHI::RHIDevice *device) { device_ = device; }
            void shutdown();

            // Returns nullptr (and logs once) when the pipeline cannot be built.
            RHI::RHIPipeline *get(const PipelineKey &key, const char *debug_name = nullptr);
            // A failed speculative creation must not poison the on-demand path.
            bool prewarm(const PipelineKey &key) { return lookup(key, nullptr, true) != nullptr; }
            const PipelineCounts &counts() const { return counts_; }
            size_t size() const { return pipelines_.size(); }

            static RHI::VertexLayout vertexLayout(VertexLayoutKind kind);

        private:
            RHI::RHIPipeline *lookup(const PipelineKey &key, const char *debug_name, bool speculative);
            RHI::RHIPipeline *create(const PipelineKey &key, const char *debug_name);
            PipelineCounts counts_;
            RHI::RHIDevice *device_ = nullptr;
            std::unordered_map<PipelineKey, RHI::RHIPipeline *, PipelineKeyHasher> pipelines_;
        };

    } // namespace Render
} // namespace Genesis

#endif /* __GENESIS_PIPELINE_CACHE_HPP__ */
