/*
 * Genesis Render - graphics pipeline cache implementation.
 */
#include "renderer/pipeline_cache.hpp"
#include "renderer/gaussian_splat.hpp"
#include "renderer/render_internal.hpp"
#include "foundation_layer/genesis_log.hpp"

#include <chrono>
#include <cstring>

namespace Genesis
{
    namespace Render
    {
        namespace
        {
            bool strEq(const char *a, const char *b)
            {
                if (a == b) return true;
                if (!a || !b) return false;
                return std::strcmp(a, b) == 0;
            }

            uint64_t hashStr(const char *s, uint64_t h)
            {
                if (!s) return h ^ 0xffull;
                for (const unsigned char *p = (const unsigned char *)s; *p; ++p)
                {
                    h ^= (uint64_t)(*p);
                    h *= 1099511628211ull;
                }
                return h;
            }
        } // namespace

        PipelineKey PipelineKey::canonical() const
        {
            PipelineKey key = *this;
            if (depth_format == RHI::PixelFormat::Undefined) key.depth_test = false;
            if (!key.depth_test)
            {
                key.depth_write = false;
                key.depth_compare = RHI::CompareOp::LessOrEqual;
            }
            return key;
        }

        PipelineKey PipelineKey::fullscreen(const char *fragment, const RHI::RHIResourceLayout *layout,
                                             RHI::PixelFormat color, RHI::PixelFormat depth, bool test)
        {
            PipelineKey key;
            key.vertex_shader = "common/fullscreen.vert";
            key.fragment_shader = fragment;
            key.layout = &layout->desc();
            key.vertex_layout = VertexLayoutKind::Fullscreen;
            key.cull = RHI::CullMode::None;
            key.depth_test = test;
            key.depth_write = false;
            key.color_format = color;
            key.depth_format = depth;
            return key;
        }

        uint64_t PipelineKey::hash() const
        {
            uint64_t h = 1469598103934665603ull;
            auto mix = [&](uint64_t v) { h ^= v; h *= 1099511628211ull; };
            h = hashStr(vertex_shader, h);
            mix(0x9e3779b97f4a7c15ull);
            h = hashStr(fragment_shader, h);
            mix((uint64_t)(uintptr_t)layout);
            mix((uint64_t)vertex_layout);
            mix((uint64_t)topology);
            mix((uint64_t)cull);
            mix((uint64_t)polygon);
            mix(depth_test ? 1 : 0);
            mix(depth_write ? 1 : 0);
            mix((uint64_t)depth_compare);
            mix((uint64_t)blend);
            mix((uint64_t)color_format);
            mix((uint64_t)depth_format);
            return h;
        }

        bool PipelineKey::operator==(const PipelineKey &o) const
        {
            return layout == o.layout &&
                   vertex_layout == o.vertex_layout &&
                   topology == o.topology &&
                   cull == o.cull &&
                   polygon == o.polygon &&
                   depth_test == o.depth_test &&
                   depth_write == o.depth_write &&
                   depth_compare == o.depth_compare &&
                   blend == o.blend &&
                   color_format == o.color_format &&
                   depth_format == o.depth_format &&
                   strEq(vertex_shader, o.vertex_shader) &&
                   strEq(fragment_shader, o.fragment_shader);
        }

        RHI::VertexLayout PipelineCache::vertexLayout(VertexLayoutKind kind)
        {
            switch (kind)
            {
            case VertexLayoutKind::Mesh: return detail::meshVertexLayout();
            case VertexLayoutKind::Fullscreen: return detail::quadVertexLayout();
            case VertexLayoutKind::Line: return detail::lineVertexLayout();
            case VertexLayoutKind::Batch: return detail::batchVertexLayout();
            case VertexLayoutKind::GaussianSplat:
            {
                RHI::VertexLayout layout;
                layout.per_instance = true;
                layout.stride = sizeof(Gaussian::ProjectedSplat);
                layout.attributes = {{0, RHI::VertexFormat::Float4, 0}, {1, RHI::VertexFormat::Float4, 16},
                                     {2, RHI::VertexFormat::Float4, 32}, {3, RHI::VertexFormat::Float2, 48}};
                return layout;
            }
            case VertexLayoutKind::Particle:
            {
                RHI::VertexLayout layout;
                layout.per_instance = true;
                layout.stride = 80;
                layout.attributes = {{0, RHI::VertexFormat::Float4, 0}, {1, RHI::VertexFormat::Float4, 32},
                                     {2, RHI::VertexFormat::Float4, 48}};
                return layout;
            }
            case VertexLayoutKind::ImGui: return detail::imguiVertexLayout();
            case VertexLayoutKind::MeshPositionOnly: return detail::meshPositionVertexLayout();
            case VertexLayoutKind::MeshletEmu: return detail::meshletEmuVertexLayout();
            }
            return detail::meshVertexLayout();
        }

        RHI::RHIPipeline *PipelineCache::get(const PipelineKey &key, const char *debug_name)
        {
            return lookup(key, debug_name, false);
        }

        RHI::RHIPipeline *PipelineCache::lookup(const PipelineKey &request, const char *debug_name, bool speculative)
        {
            const auto key = request.canonical();
            auto it = pipelines_.find(key);
            if (it != pipelines_.end())
            {
                if (it->second) ++counts_.hits;
                else ++counts_.failed;
                return it->second;
            }

            const auto start = std::chrono::steady_clock::now();
            auto *pipeline = create(key, debug_name);
            counts_.create_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            if (pipeline) ++counts_.created;
            else ++counts_.failed;
            if (pipeline || !speculative) pipelines_.emplace(key, pipeline);
            return pipeline;
        }

        RHI::RHIPipeline *PipelineCache::create(const PipelineKey &key, const char *debug_name)
        {
            if (!device_ || !key.vertex_shader || !key.fragment_shader) return nullptr;
            RHI::PipelineDesc d;
            d.name = debug_name ? debug_name : (std::string(key.vertex_shader) + "+" + key.fragment_shader);
            RHI::ShaderStageDesc vs, fs;
            if (!detail::fillShaderStage(key.vertex_shader, device_->backend(), RHI::ShaderStageFlagBits::Vertex, vs) ||
                !detail::fillShaderStage(key.fragment_shader, device_->backend(), RHI::ShaderStageFlagBits::Fragment, fs))
            {
                return nullptr;
            }
            d.shaders = {vs, fs};
            d.vertex_layout = vertexLayout(key.vertex_layout);
            d.topology = key.topology;
            d.rasterizer.cull_mode = key.cull;
            d.rasterizer.front_face = RHI::FrontFace::CounterClockwise;
            d.rasterizer.polygon_mode = key.polygon;
            d.depth_stencil.depth_test = key.depth_test;
            d.depth_stencil.depth_write = key.depth_write;
            d.depth_stencil.depth_compare = key.depth_compare;

            RHI::BlendAttachmentState &b = d.blend.attachments[0];
            d.blend.attachment_count = 1;
            switch (key.blend)
            {
            case BlendPreset::Opaque:
                b.blend_enable = false;
                break;
            case BlendPreset::Alpha:
                b.blend_enable = true;
                b.src_color = RHI::BlendFactor::SrcAlpha;
                b.dst_color = RHI::BlendFactor::OneMinusSrcAlpha;
                b.src_alpha = RHI::BlendFactor::One;
                b.dst_alpha = RHI::BlendFactor::OneMinusSrcAlpha;
                break;
            case BlendPreset::Additive:
                b.blend_enable = true;
                b.src_color = RHI::BlendFactor::SrcAlpha;
                b.dst_color = RHI::BlendFactor::One;
                b.src_alpha = RHI::BlendFactor::Zero;
                b.dst_alpha = RHI::BlendFactor::One;
                break;
            case BlendPreset::Premultiplied:
                b.blend_enable = true;
                b.src_color = RHI::BlendFactor::One;
                b.dst_color = RHI::BlendFactor::OneMinusSrcAlpha;
                b.src_alpha = RHI::BlendFactor::One;
                b.dst_alpha = RHI::BlendFactor::OneMinusSrcAlpha;
                break;
            case BlendPreset::HalfResAlpha:
                b.blend_enable = true;
                b.src_color = RHI::BlendFactor::SrcAlpha;
                b.dst_color = RHI::BlendFactor::OneMinusSrcAlpha;
                b.src_alpha = RHI::BlendFactor::Zero;
                b.dst_alpha = RHI::BlendFactor::OneMinusSrcAlpha;
                break;
            case BlendPreset::HalfResComposite:
                b.blend_enable = true;
                b.src_color = RHI::BlendFactor::One;
                b.dst_color = RHI::BlendFactor::SrcAlpha;
                b.src_alpha = RHI::BlendFactor::Zero;
                b.dst_alpha = RHI::BlendFactor::One;
                break;
            }
            if (key.layout) d.resource_layout = *key.layout;
            d.color_formats[0] = key.color_format;
            d.color_format_count = 1;
            d.depth_format = key.depth_format;

            RHI::RHIPipeline *p = device_->createPipeline(d);
            if (!p) GEN_LOG_ERROR("[Pipeline] failed to create '%s'", d.name.c_str());
            return p;
        }

        void PipelineCache::shutdown()
        {
            for (auto &kv : pipelines_)
                if (kv.second) device_->destroyPipeline(kv.second);
            pipelines_.clear();
            counts_ = {};
            device_ = nullptr;
        }

    } // namespace Render
} // namespace Genesis
