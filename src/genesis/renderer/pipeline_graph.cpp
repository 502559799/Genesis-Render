/*
 * Genesis Render - Data-driven Visual Pipeline Graph implementation
 */
#include "renderer/pipeline_graph.hpp"
#include "foundation_layer/genesis_log.hpp"
#include "resource/resource_types.hpp"

#include "external/json.hpp"

#include <algorithm>
#include <fstream>

namespace Genesis
{
    namespace Render
    {
        using Json = nlohmann::json;

        namespace
        {
            const std::vector<GraphNodeSpec> &registry()
            {
                static const std::vector<GraphNodeSpec> kSpecs = {
                    {
                        GraphNodeKind::DirectionalShadow,
                        "shadow_map",
                        "Directional Shadow",
                        "Sources & Geometry",
                        "Renders directional sun shadow depth map with configurable PCF & bias.",
                        Math::Color(0.32f, 0.36f, 0.52f, 1.0f),
                        {},
                        {{"Shadow Map", GraphPinType::ShadowMap, false}}
                    },
                    {
                        GraphNodeKind::ScenePass,
                        "scene_pass",
                        "Scene Geometry",
                        "Sources & Geometry",
                        "Rasterizes skybox, PBR+IBL meshes, particles and debug primitives into HDR + Depth.",
                        Math::Color(0.20f, 0.52f, 0.78f, 1.0f),
                        {{"Shadow Map", GraphPinType::ShadowMap, true}},
                        {{"HDR Color", GraphPinType::HdrColor, false},
                         {"Scene Depth", GraphPinType::DepthBuffer, false}}
                    },
                    {
                        GraphNodeKind::SSAO,
                        "ssao",
                        "Screen-Space AO",
                        "HDR Lighting & Tonemap",
                        "Hemisphere depth ambient occlusion + separable bilateral Gaussian blur.",
                        Math::Color(0.24f, 0.62f, 0.56f, 1.0f),
                        {{"Scene Depth", GraphPinType::DepthBuffer, false}},
                        {{"AO Mask", GraphPinType::AmbientOcclusion, false}}
                    },
                    {
                        GraphNodeKind::Bloom,
                        "bloom",
                        "Soft-Knee Bloom",
                        "HDR Lighting & Tonemap",
                        "Extracts bright HDR highlights and runs H/V Gaussian bloom pyramid.",
                        Math::Color(0.76f, 0.52f, 0.18f, 1.0f),
                        {{"HDR Color", GraphPinType::HdrColor, false}},
                        {{"Bloom Glow", GraphPinType::BloomBuffer, false}}
                    },
                    {
                        GraphNodeKind::HdrComposite,
                        "hdr_composite",
                        "HDR Composite & Tonemap",
                        "HDR Lighting & Tonemap",
                        "Combines HDR scene, SSAO and Bloom with Exposure + ACES/Reinhard tone mapping.",
                        Math::Color(0.68f, 0.36f, 0.22f, 1.0f),
                        {{"HDR Color", GraphPinType::HdrColor, false},
                         {"AO Mask", GraphPinType::AmbientOcclusion, true},
                         {"Bloom Glow", GraphPinType::BloomBuffer, true}},
                        {{"Linear LDR", GraphPinType::ColorImage, false}}
                    },
                    {
                        GraphNodeKind::GaussianBlur,
                        "gaussian_blur",
                        "Gaussian Soft Blur",
                        "Post FX Filters",
                        "25-tap Gaussian blur filter with adjustable strength and kernel radius.",
                        Math::Color(0.46f, 0.36f, 0.74f, 1.0f),
                        {{"Image In", GraphPinType::ColorImage, false}},
                        {{"Blurred", GraphPinType::ColorImage, false}}
                    },
                    {
                        GraphNodeKind::SobelEdge,
                        "sobel_edge",
                        "Sobel Neon Outline",
                        "Post FX Filters",
                        "3x3 Sobel luminance gradient edge detector with customizable neon tint.",
                        Math::Color(0.14f, 0.68f, 0.78f, 1.0f),
                        {{"Image In", GraphPinType::ColorImage, false}},
                        {{"Outlined", GraphPinType::ColorImage, false}}
                    },
                    {
                        GraphNodeKind::ChromaticAberration,
                        "chromatic_aberration",
                        "Chromatic Aberration",
                        "Post FX Filters",
                        "Radial RGB lens dispersion increasing toward viewport corners.",
                        Math::Color(0.68f, 0.24f, 0.62f, 1.0f),
                        {{"Image In", GraphPinType::ColorImage, false}},
                        {{"Dispersed", GraphPinType::ColorImage, false}}
                    },
                    {
                        GraphNodeKind::ColorGrade,
                        "color_grade",
                        "Color Grading & Mood",
                        "Post FX Filters",
                        "Tint / Sepia / Grayscale / Invert grading with saturation & vignette controls.",
                        Math::Color(0.62f, 0.44f, 0.24f, 1.0f),
                        {{"Image In", GraphPinType::ColorImage, false}},
                        {{"Graded", GraphPinType::ColorImage, false}}
                    },
                    {
                        GraphNodeKind::StylizedFX,
                        "stylized_fx",
                        "Stylized Pixel / CRT",
                        "Post FX Filters",
                        "Retro Pixelate mosaic, Posterize quantization or CRT Scanlines.",
                        Math::Color(0.56f, 0.26f, 0.44f, 1.0f),
                        {{"Image In", GraphPinType::ColorImage, false}},
                        {{"Stylized", GraphPinType::ColorImage, false}}
                    },
                    {
                        GraphNodeKind::TwoWayBlend,
                        "two_way_blend",
                        "Branch Blend / Split Wipe",
                        "Compositing & Output",
                        "Merges two parallel pipeline branches via Split-Screen Wipe, Crossfade, Additive or Multiply.",
                        Math::Color(0.22f, 0.66f, 0.40f, 1.0f),
                        {{"Branch A", GraphPinType::ColorImage, false},
                         {"Branch B", GraphPinType::ColorImage, false}},
                        {{"Merged", GraphPinType::ColorImage, false}}
                    },
                    {
                        GraphNodeKind::ViewportOutput,
                        "viewport_output",
                        "Viewport Output",
                        "Compositing & Output",
                        "Final display sink with sRGB/Gamma encoding; backward culling starts here.",
                        Math::Color(0.78f, 0.26f, 0.28f, 1.0f),
                        {{"Final Image", GraphPinType::ColorImage, false}},
                        {}
                    },
                    {GraphNodeKind::PostProcess, "post_process", "Post Effect", "Post FX Filters",
                     "Applies any built-in fullscreen effect.", {0.4f,0.45f,0.7f,1},
                     {{"Image", GraphPinType::ColorImage}}, {{"Result", GraphPinType::ColorImage}}},
                    {GraphNodeKind::CameraCommands, "camera_commands", "Camera Event", "Command Buffers",
                     "Composites the selected event at this point in the frame.", {0.2f,0.55f,0.6f,1},
                     {{"Image", GraphPinType::ColorImage, true}}, {{"Result", GraphPinType::ColorImage}}},
                    {GraphNodeKind::CustomCommands, "custom_commands", "Custom Buffers", "Command Buffers",
                     "Executes the registered custom command buffers.", {0.2f,0.55f,0.6f,1},
                     {{"Image", GraphPinType::ColorImage, true}}, {{"Result", GraphPinType::ColorImage}}},
                    {GraphNodeKind::RayTrace, "ray_trace", "Ray Tracing", "Sources & Geometry",
                     "Traces the RayTracingAPI sphere scene with the active camera.", {0.2f,0.6f,0.6f,1},
                     {}, {{"Image", GraphPinType::ColorImage}}},
                    {GraphNodeKind::HybridTrace, "hybrid_trace", "Hybrid Ray Query", "Sources & Geometry",
                     "Raster GBuffer, ray queries and denoise on scene geometry.", {0.2f,0.6f,0.6f,1},
                     {}, {{"Image", GraphPinType::ColorImage}}},
                    {GraphNodeKind::GaussianSplats, "gaussian_splats", "Gaussian Splats", "Sources & Geometry",
                     "Projects and composites one PLY, SPLAT or SPZ cloud using EWA.", {0.25f,0.55f,0.7f,1},
                     {{"Background", GraphPinType::ColorImage, true}}, {{"Image", GraphPinType::ColorImage}}},
                    {GraphNodeKind::ScreenText, "screen_text", "Screen Text", "Compositing & Output",
                     "Draws screen-space ECS labels at this point in the frame.", {0.2f,0.55f,0.6f,1},
                     {{"Image", GraphPinType::ColorImage, true}}, {{"Result", GraphPinType::ColorImage}}},
                    {GraphNodeKind::TAA, "taa", "Temporal AA (TAA)", "HDR Lighting & Tonemap",
                     "Halton subpixel jitter with depth-dilated reprojection and YCoCg variance clipping.",
                     {0.26f, 0.58f, 0.82f, 1.0f},
                     {{"HDR Color", GraphPinType::HdrColor, false},
                      {"Scene Depth", GraphPinType::DepthBuffer, true}},
                     {{"Resolved HDR", GraphPinType::HdrColor, false}}},
                    {GraphNodeKind::ScreenReflection, "screen_reflection", "Floor Reflection (SSR)", "HDR Lighting & Tonemap",
                     "Trace visible objects on a horizontal plane at Floor Y. Connect depth from the same camera. Misses keep the original lighting.",
                     {0.17f, 0.49f, 0.62f, 1.f},
                     {{"HDR Color", GraphPinType::HdrColor}, {"Scene Depth", GraphPinType::DepthBuffer}},
                     {{"Reflected HDR", GraphPinType::HdrColor}}},
                    {GraphNodeKind::DepthOfField, "depth_of_field", "Depth of Field", "HDR Lighting & Tonemap",
                     "Keep the focus band sharp. Blur increases with distance from focus. Use the same camera's depth before HDR Composite.",
                     {0.17f, 0.49f, 0.62f, 1.f},
                     {{"HDR Color", GraphPinType::HdrColor}, {"Scene Depth", GraphPinType::DepthBuffer}},
                     {{"Focused HDR", GraphPinType::HdrColor}}},
                    {GraphNodeKind::ColorLut, "color_lut", "Color LUT", "Post FX Filters",
                     "Apply a 3D color lookup after HDR Composite. Use a horizontal PNG strip of N blue slices, red across, green down.",
                     {0.54f, 0.32f, 0.58f, 1.f},
                     {{"Linear LDR", GraphPinType::ColorImage}}, {{"Graded", GraphPinType::ColorImage}}},
                    {GraphNodeKind::FXAA, "fxaa", "Spatial AA (FXAA)", "Post FX Filters",
                     "Smooth high-contrast edges in a single frame. Place after HDR Composite and grading, before Viewport Output.",
                     {0.26f, 0.58f, 0.82f, 1.f},
                     {{"Image", GraphPinType::ColorImage}}, {{"Antialiased", GraphPinType::ColorImage}}}
                };
                return kSpecs;
            }
        } // namespace

        PipelineGraph::PipelineGraph()
        {
            loadPreset(PipelinePreset::SplitNeonVsPbr);
        }

        void PipelineGraph::clear()
        {
            nodes_.clear();
            links_.clear();
            compiled_index_.clear();
            input_offsets_.clear();
            input_links_.clear();
            compiled_order_.clear();
            next_node_id_ = 1;
            next_link_id_ = 1;
            solo_node_id_ = 0;
            dirty_ = true;
        }

        const char *PipelineGraph::presetName(PipelinePreset preset)
        {
            switch (preset)
            {
            case PipelinePreset::CinematicPbr: return "Cinematic PBR (Shadow + SSAO + Bloom + ACES)";
            case PipelinePreset::SplitNeonVsPbr: return "Split-Screen Wipe: PBR vs Neon Sobel Branch";
            case PipelinePreset::DreamySoftGlow: return "Dual-Branch Dreamy Soft-Focus + Warm Grade";
            case PipelinePreset::RetroCyberCrt: return "Retro Cyber CRT (Pixelate + Scanline + Lens)";
            case PipelinePreset::MaterialGlow: return "Material glow (Scene + Bloom + ACES)";
            case PipelinePreset::CameraEffects: return "Camera effects (Floor SSR + DOF + LUT + FXAA + sRGB)";
            default: return "Custom Pipeline";
            }
        }

        const GraphNodeSpec &PipelineGraph::nodeSpec(GraphNodeKind kind)
        {
            const auto &reg = registry();
            const size_t idx = (size_t)kind < reg.size() ? (size_t)kind : 0;
            return reg[idx];
        }

        bool PipelineGraph::nodeKindFromId(const std::string &type_id, GraphNodeKind &out)
        {
            for (const GraphNodeSpec &s : registry())
            {
                if (type_id == s.type_id)
                {
                    out = s.kind;
                    return true;
                }
            }
            return false;
        }

        bool PipelineGraph::pinsCompatible(GraphPinType output_type, GraphPinType input_type)
        {
            if (output_type == input_type) return true;
            // Allow piping HDR/Bloom/AO textures into generic ColorImage post/preview inputs
            if (input_type == GraphPinType::ColorImage &&
                (output_type == GraphPinType::HdrColor ||
                 output_type == GraphPinType::BloomBuffer ||
                 output_type == GraphPinType::AmbientOcclusion ||
                 output_type == GraphPinType::ShadowMap))
            {
                return true;
            }
            if (input_type == GraphPinType::HdrColor && output_type == GraphPinType::ColorImage)
                return true;
            return false;
        }

        void PipelineGraph::applyDefaultNodeParams(GraphNode &n)
        {
            switch (n.kind)
            {
            case GraphNodeKind::DirectionalShadow:
                // x = strength, y = pcf_radius, z = bias * 1000, w = normal_bias
                n.params = Math::Vec4(0.85f, 1.6f, 0.7f, 0.02f);
                break;
            case GraphNodeKind::ScenePass:
                // x = show_skybox(1/0), y = env_scale(1.0 = default intensity), z = ibl(1/0)
                n.params = Math::Vec4(1.0f, 1.0f, 1.0f, 0.0f);
                break;
            case GraphNodeKind::SSAO:
                // x = radius, y = intensity, z = power, w = blur_radius
                n.params = Math::Vec4(0.35f, 1.6f, 2.2f, 1.5f);
                break;
            case GraphNodeKind::Bloom:
                // x = threshold, y = knee, z = intensity, w = blur_radius
                n.params = Math::Vec4(0.95f, 0.5f, 0.62f, 1.6f);
                break;
            case GraphNodeKind::HdrComposite:
                // mode: 0 None, 1 Reinhard, 2 ACES; x = exposure, y = bloom_weight, z = ao_weight, w = vignette
                n.mode = 2;
                n.params = Math::Vec4(1.15f, 0.60f, 0.85f, 0.10f);
                break;
            case GraphNodeKind::GaussianBlur:
                // x = strength, y = radius(px)
                n.params = Math::Vec4(0.85f, 2.4f, 0.0f, 0.0f);
                break;
            case GraphNodeKind::SobelEdge:
                // x = strength, y = width(px)
                n.params = Math::Vec4(2.2f, 1.3f, 0.0f, 0.0f);
                n.tint = Math::Color(0.15f, 0.92f, 1.0f, 1.0f);
                break;
            case GraphNodeKind::ChromaticAberration:
                // x = strength(1), y = dispersion(px)
                n.params = Math::Vec4(1.0f, 1.8f, 0.0f, 0.0f);
                break;
            case GraphNodeKind::ColorGrade:
                // mode: 0 Tint, 1 Sepia, 2 Grayscale, 3 Invert
                // x = effect_strength, y = saturation, z = vignette
                n.mode = 0;
                n.params = Math::Vec4(0.55f, 1.12f, 0.15f, 0.0f);
                n.tint = Math::Color(1.0f, 0.84f, 0.62f, 1.0f);
                break;
            case GraphNodeKind::StylizedFX:
                // mode: 0 Pixelate, 1 Posterize, 2 Scanline
                // x = strength, y = cell_size / levels / line_height
                n.mode = 0;
                n.params = Math::Vec4(0.55f, 4.0f, 0.0f, 0.0f);
                break;
            case GraphNodeKind::TwoWayBlend:
                // mode: 0 Split-Screen Wipe, 1 Crossfade Mix, 2 Additive Glow, 3 Multiply
                // x = factor / wipe_x [0..1], y = line_width
                n.mode = 0;
                n.params = Math::Vec4(0.52f, 2.5f, 0.0f, 0.0f);
                break;
            case GraphNodeKind::GaussianSplats:
                n.params = Math::Vec4(1.f, 1.f, 4096.f, 0.f);
                n.tint = Math::Color::white();
                break;
            case GraphNodeKind::CameraCommands:
                n.mode = 5; // Overlay
                break;
            case GraphNodeKind::PostProcess:
                n.params = Math::Vec4(1, 2, 0, 0);
                n.tint = Math::Color::white();
                break;
            case GraphNodeKind::HybridTrace:
                n.mode = HybridDiffuseGI;
                n.params = Math::Vec4(1, 0.8f, 0.9f, 1); // shadows, AO radius, reflection strength, denoise
                break;
            case GraphNodeKind::ViewportOutput:
                // mode 0 = legacy gamma, 1 = IEC sRGB. x = legacy gamma
                n.params = Math::Vec4(2.2f, 1.0f, 0.0f, 0.0f);
                break;
            case GraphNodeKind::ScreenReflection:
                n.params = Math::Vec4(.52f, 0.f, 12.f, .15f); // strength, plane Y, distance, thickness
                break;
            case GraphNodeKind::DepthOfField:
                n.params = Math::Vec4(6.f, 1.f, 14.f, 7.f); // focus, sharp width, aperture, max radius at 1080p
                break;
            case GraphNodeKind::ColorLut:
                n.params = Math::Vec4(1.f, 0.f, 0.f, 0.f);
                break;
            case GraphNodeKind::FXAA:
                n.params = Math::Vec4(1.f, .125f, .04f, 0.f); // strength, relative and absolute edge thresholds
                break;
            case GraphNodeKind::TAA:
                // x = blend, y = variance_gamma, z = sharpen, w = unused
                n.params = Math::Vec4(0.88f, 1.25f, 0.15f, 0.0f);
                break;
            default:
                break;
            }
        }

        uint32_t PipelineGraph::addNode(GraphNodeKind kind, const Math::Vec2 &canvas_pos)
        {
            const GraphNodeSpec &spec = nodeSpec(kind);
            GraphNode n;
            n.id = next_node_id_++;
            n.kind = kind;
            n.title = spec.display_name;
            n.pos = canvas_pos;
            applyDefaultNodeParams(n);
            nodes_.push_back(std::move(n));
            dirty_ = true;
            return nodes_.back().id;
        }

        bool PipelineGraph::removeNode(uint32_t node_id)
        {
            auto it = std::find_if(nodes_.begin(), nodes_.end(),
                                   [node_id](const GraphNode &n) { return n.id == node_id; });
            if (it == nodes_.end()) return false;
            nodes_.erase(it);
            links_.erase(std::remove_if(links_.begin(), links_.end(),
                                        [node_id](const GraphLink &l)
                                        { return l.from_node == node_id || l.to_node == node_id; }),
                         links_.end());
            if (solo_node_id_ == node_id) solo_node_id_ = 0;
            dirty_ = true;
            return true;
        }

        GraphNode *PipelineGraph::findNode(uint32_t node_id)
        {
            for (GraphNode &n : nodes_)
                if (n.id == node_id) return &n;
            return nullptr;
        }

        const GraphNode *PipelineGraph::findNode(uint32_t node_id) const
        {
            for (const GraphNode &n : nodes_)
                if (n.id == node_id) return &n;
            return nullptr;
        }

        const GraphLink *PipelineGraph::findInputLink(uint32_t to_node, uint32_t to_slot) const
        {
            for (const GraphLink &l : links_)
                if (l.to_node == to_node && l.to_slot == to_slot) return &l;
            return nullptr;
        }

        const GraphLink *PipelineGraph::executionInput(uint32_t node, uint32_t slot) const
        {
            const int32_t index = compiledIndex(node);
            if (index < 0 || size_t(index) + 1 >= input_offsets_.size()) return nullptr;
            const auto first = input_offsets_[index];
            if (slot >= input_offsets_[index + 1] - first) return nullptr;
            const auto link = input_links_[first + slot];
            return link < links_.size() ? &links_[link] : nullptr;
        }

        bool PipelineGraph::wouldCreateCycle(uint32_t from_node, uint32_t to_node) const
        {
            if (from_node == to_node) return true;
            if (nodes_.empty() || links_.empty()) return false;

            uint32_t max_id = std::max(from_node, to_node);
            for (const GraphNode &n : nodes_) max_id = std::max(max_id, n.id);
            for (const GraphLink &l : links_) max_id = std::max({max_id, l.from_node, l.to_node});

            // Flat byte-marker + vector queue avoids per-query hash-set / deque allocations.
            std::vector<uint8_t> visited((size_t)max_id + 1, 0);
            std::vector<uint32_t> queue;
            queue.reserve(nodes_.size());
            visited[to_node] = 1;
            queue.push_back(to_node);

            for (size_t head = 0; head < queue.size(); ++head)
            {
                const uint32_t cur = queue[head];
                for (const GraphLink &l : links_)
                {
                    if (l.from_node != cur) continue;
                    if (l.to_node == from_node) return true;
                    if (!visited[l.to_node])
                    {
                        visited[l.to_node] = 1;
                        queue.push_back(l.to_node);
                    }
                }
            }
            return false;
        }

        bool PipelineGraph::addLink(uint32_t from_node, uint32_t from_slot,
                                    uint32_t to_node, uint32_t to_slot,
                                    std::string *reason_out)
        {
            const GraphNode *src = findNode(from_node);
            const GraphNode *dst = findNode(to_node);
            if (!src || !dst)
            {
                if (reason_out) *reason_out = "Source or destination node does not exist";
                return false;
            }
            const GraphNodeSpec &src_spec = nodeSpec(src->kind);
            const GraphNodeSpec &dst_spec = nodeSpec(dst->kind);
            if (from_slot >= src_spec.outputs.size() || to_slot >= dst_spec.inputs.size())
            {
                if (reason_out) *reason_out = "Pin index out of range";
                return false;
            }
            if (!pinsCompatible(src_spec.outputs[from_slot].type, dst_spec.inputs[to_slot].type))
            {
                if (reason_out) *reason_out = "Incompatible pin types";
                return false;
            }
            if (wouldCreateCycle(from_node, to_node))
            {
                if (reason_out) *reason_out = "Connection rejected: would create a cycle in the pipeline DAG";
                return false;
            }

            // Single-producer per input pin: replace existing link on (to_node, to_slot)
            disconnectInput(to_node, to_slot);

            GraphLink link;
            link.id = next_link_id_++;
            link.from_node = from_node;
            link.from_slot = from_slot;
            link.to_node = to_node;
            link.to_slot = to_slot;
            links_.push_back(link);
            dirty_ = true;
            return true;
        }

        bool PipelineGraph::removeLink(uint32_t link_id)
        {
            auto it = std::find_if(links_.begin(), links_.end(),
                                   [link_id](const GraphLink &l) { return l.id == link_id; });
            if (it == links_.end()) return false;
            links_.erase(it);
            dirty_ = true;
            return true;
        }

        bool PipelineGraph::disconnectInput(uint32_t to_node, uint32_t to_slot)
        {
            const size_t before = links_.size();
            links_.erase(std::remove_if(links_.begin(), links_.end(),
                                        [to_node, to_slot](const GraphLink &l)
                                        { return l.to_node == to_node && l.to_slot == to_slot; }),
                         links_.end());
            if (links_.size() != before)
            {
                dirty_ = true;
                return true;
            }
            return false;
        }

        uint32_t PipelineGraph::culledNodeCount() const
        {
            uint32_t c = 0;
            for (const GraphNode &n : nodes_)
                if (!n.live) ++c;
            return c;
        }

        int32_t PipelineGraph::compiledIndex(uint32_t id) const
        {
            if (id < compiled_index_.size()) return compiled_index_[id];
            const GraphNode *node = findNode(id);
            return node ? int32_t(node - nodes_.data()) : -1;
        }

        bool PipelineGraph::compile(std::string *error_out)
        {
            compiled_order_.clear();
            const size_t node_count = nodes_.size();
            uint32_t max_id = 0;
            for (GraphNode &n : nodes_)
            {
                n.bypass_reason = nullptr;
                n.live = false;
                n.execution_order = -1;
                max_id = std::max(max_id, n.id);
            }
            if (node_count == 0)
            {
                dirty_ = false;
                if (error_out) *error_out = "Pipeline graph has no nodes";
                return false;
            }

            // Flat O(1) id -> dense-index table (eliminates unordered_map / unordered_set)
            compiled_index_.assign(std::min(uint64_t(max_id) + 1, uint64_t(node_count) * 2 + 1), -1);
            for (size_t i = 0; i < node_count; ++i)
                if (nodes_[i].id < compiled_index_.size()) compiled_index_[nodes_[i].id] = (int32_t)i;

            // Compile the editable wires once. Following bypasses during graph
            // construction or each draw would repeatedly scan the whole DAG.
            input_offsets_.resize(node_count + 1);
            input_offsets_[0] = 0;
            for (size_t i = 0; i < node_count; ++i)
                input_offsets_[i + 1] = input_offsets_[i] + nodeSpec(nodes_[i].kind).inputs.size();
            input_links_.assign(input_offsets_.back(), links_.size());
            for (size_t i = 0; i < links_.size(); ++i)
            {
                const auto &link = links_[i];
                const int32_t dst = compiledIndex(link.to_node);
                if (dst >= 0 && link.to_slot < nodeSpec(nodes_[dst].kind).inputs.size())
                    input_links_[input_offsets_[dst] + link.to_slot] = i;
            }
            for (auto &wire : input_links_)
            {
                for (size_t hop = 0; wire < links_.size() && hop < node_count; ++hop)
                {
                    const int32_t src = compiledIndex(links_[wire].from_node);
                    if (src < 0 || nodes_[src].enabled || !nodes_[src].isCameraFilter()) break;
                    wire = input_links_[input_offsets_[src]];
                }
            }

            // Locate sink node: either Solo node (if alive) or ViewportOutput
            int32_t sink_idx = -1;
            if (solo_node_id_ != 0 && solo_node_id_ <= max_id && compiledIndex(solo_node_id_) >= 0)
            {
                sink_idx = compiledIndex(solo_node_id_);
            }
            else
            {
                for (size_t i = 0; i < node_count; ++i)
                {
                    if (nodes_[i].kind == GraphNodeKind::ViewportOutput && nodes_[i].enabled)
                    {
                        sink_idx = (int32_t)i;
                        break;
                    }
                }
            }
            if (sink_idx < 0)
            {
                if (error_out) *error_out = "Pipeline graph has no enabled Viewport Output node";
                return false;
            }

            // 1. Backward reachability pass (dead-node culling) over dense indices
            std::vector<uint8_t> reachable(node_count, 0);
            std::vector<int32_t> rev_q;
            rev_q.reserve(node_count);
            reachable[(size_t)sink_idx] = 1;
            rev_q.push_back(sink_idx);
            for (size_t head = 0; head < rev_q.size(); ++head)
            {
                const auto dst = rev_q[head];
                for (size_t pin = input_offsets_[dst]; pin < input_offsets_[dst + 1]; ++pin)
                {
                    const auto wire = input_links_[pin];
                    if (wire >= links_.size()) continue;
                    const int32_t up_idx = compiledIndex(links_[wire].from_node);
                    if (up_idx < 0 || !nodes_[(size_t)up_idx].enabled) continue;
                    if (!reachable[(size_t)up_idx])
                    {
                        reachable[(size_t)up_idx] = 1;
                        rev_q.push_back(up_idx);
                    }
                }
            }

            // 2. Kahn's topological sort over live subgraph using flat CSR-like vectors
            std::vector<int32_t> indegree(node_count, 0);
            std::vector<std::vector<int32_t>> adj(node_count);
            for (const GraphLink &l : links_)
            {
                if (l.from_node > max_id || l.to_node > max_id) continue;
                const auto *active = executionInput(l.to_node, l.to_slot);
                if (!active) continue;
                const int32_t u = compiledIndex(active->from_node);
                const int32_t v = compiledIndex(l.to_node);
                if (u < 0 || v < 0 || !reachable[(size_t)u] || !reachable[(size_t)v]) continue;
                adj[(size_t)u].push_back(v);
                indegree[(size_t)v]++;
            }

            // Preserve creation/layout order among zero-indegree peers for determinism
            std::vector<int32_t> ready;
            ready.reserve(rev_q.size());
            for (size_t i = 0; i < node_count; ++i)
            {
                if (reachable[i] && indegree[i] == 0)
                    ready.push_back((int32_t)i);
            }

            compiled_order_.reserve(rev_q.size());
            for (size_t head = 0; head < ready.size(); ++head)
            {
                const int32_t u = ready[head];
                compiled_order_.push_back(nodes_[(size_t)u].id);
                for (int32_t v : adj[(size_t)u])
                {
                    if (--indegree[(size_t)v] == 0)
                        ready.push_back(v);
                }
            }

            if (compiled_order_.size() != rev_q.size())
            {
                compiled_order_.clear();
                if (error_out) *error_out = "Cycle detected in pipeline graph";
                return false;
            }

            for (size_t i = 0; i < compiled_order_.size(); ++i)
            {
                const int32_t nidx = compiledIndex(compiled_order_[i]);
                if (nidx >= 0)
                {
                    nodes_[(size_t)nidx].live = true;
                    nodes_[(size_t)nidx].execution_order = (int)i;
                }
            }
            dirty_ = false;
            return true;
        }

        void PipelineGraph::loadPreset(PipelinePreset preset)
        {
            clear();
            name_ = presetName(preset);

            if (preset == PipelinePreset::CinematicPbr)
            {
                const uint32_t n_shd = addNode(GraphNodeKind::DirectionalShadow, Math::Vec2(40.0f, 70.0f));
                const uint32_t n_scn = addNode(GraphNodeKind::ScenePass, Math::Vec2(270.0f, 110.0f));
                const uint32_t n_ao  = addNode(GraphNodeKind::SSAO, Math::Vec2(530.0f, 220.0f));
                const uint32_t n_blm = addNode(GraphNodeKind::Bloom, Math::Vec2(530.0f, 40.0f));
                const uint32_t n_cmp = addNode(GraphNodeKind::HdrComposite, Math::Vec2(790.0f, 110.0f));
                const uint32_t n_out = addNode(GraphNodeKind::ViewportOutput, Math::Vec2(1060.0f, 130.0f));

                addLink(n_shd, 0, n_scn, 0);
                addLink(n_scn, 0, n_cmp, 0);
                addLink(n_scn, 1, n_ao,  0);
                addLink(n_scn, 0, n_blm, 0);
                addLink(n_ao,  0, n_cmp, 1);
                addLink(n_blm, 0, n_cmp, 2);
                addLink(n_cmp, 0, n_out, 0);
            }
            else if (preset == PipelinePreset::SplitNeonVsPbr)
            {
                const uint32_t n_shd = addNode(GraphNodeKind::DirectionalShadow, Math::Vec2(30.0f, 60.0f));
                const uint32_t n_scn = addNode(GraphNodeKind::ScenePass, Math::Vec2(245.0f, 95.0f));
                const uint32_t n_ao  = addNode(GraphNodeKind::SSAO, Math::Vec2(475.0f, 235.0f));
                const uint32_t n_blm = addNode(GraphNodeKind::Bloom, Math::Vec2(475.0f, 35.0f));
                const uint32_t n_cmp = addNode(GraphNodeKind::HdrComposite, Math::Vec2(705.0f, 105.0f));
                const uint32_t n_edg = addNode(GraphNodeKind::SobelEdge, Math::Vec2(945.0f, 235.0f));
                const uint32_t n_chr = addNode(GraphNodeKind::ChromaticAberration, Math::Vec2(1170.0f, 235.0f));
                const uint32_t n_mix = addNode(GraphNodeKind::TwoWayBlend, Math::Vec2(1395.0f, 105.0f));
                const uint32_t n_out = addNode(GraphNodeKind::ViewportOutput, Math::Vec2(1630.0f, 125.0f));

                if (GraphNode *edge = findNode(n_edg))
                {
                    edge->params = Math::Vec4(2.4f, 1.3f, 0.0f, 0.0f);
                    edge->tint = Math::Color(0.12f, 0.95f, 1.0f, 1.0f);
                }
                if (GraphNode *mix = findNode(n_mix))
                {
                    mix->mode = 0; // Split-Screen Wipe
                    mix->params = Math::Vec4(0.52f, 2.5f, 0.0f, 0.0f);
                }

                addLink(n_shd, 0, n_scn, 0);
                addLink(n_scn, 0, n_cmp, 0);
                addLink(n_scn, 1, n_ao,  0);
                addLink(n_scn, 0, n_blm, 0);
                addLink(n_ao,  0, n_cmp, 1);
                addLink(n_blm, 0, n_cmp, 2);
                // Branch A: Clean Cinematic PBR
                addLink(n_cmp, 0, n_mix, 0);
                // Branch B: Stylized Cyber Sobel + Lens Dispersion
                addLink(n_cmp, 0, n_edg, 0);
                addLink(n_edg, 0, n_chr, 0);
                addLink(n_chr, 0, n_mix, 1);
                addLink(n_mix, 0, n_out, 0);
            }
            else if (preset == PipelinePreset::DreamySoftGlow)
            {
                const uint32_t n_shd = addNode(GraphNodeKind::DirectionalShadow, Math::Vec2(30.0f, 70.0f));
                const uint32_t n_scn = addNode(GraphNodeKind::ScenePass, Math::Vec2(250.0f, 100.0f));
                const uint32_t n_blm = addNode(GraphNodeKind::Bloom, Math::Vec2(490.0f, 220.0f));
                const uint32_t n_cmp = addNode(GraphNodeKind::HdrComposite, Math::Vec2(720.0f, 100.0f));
                const uint32_t n_blr = addNode(GraphNodeKind::GaussianBlur, Math::Vec2(960.0f, 225.0f));
                const uint32_t n_grd = addNode(GraphNodeKind::ColorGrade, Math::Vec2(1185.0f, 225.0f));
                const uint32_t n_mix = addNode(GraphNodeKind::TwoWayBlend, Math::Vec2(1410.0f, 105.0f));
                const uint32_t n_out = addNode(GraphNodeKind::ViewportOutput, Math::Vec2(1635.0f, 120.0f));

                if (GraphNode *blr = findNode(n_blr)) blr->params = Math::Vec4(1.0f, 3.2f, 0.0f, 0.0f);
                if (GraphNode *grd = findNode(n_grd))
                {
                    grd->mode = 0; // Warm Tint
                    grd->params = Math::Vec4(0.65f, 1.18f, 0.18f, 0.0f);
                    grd->tint = Math::Color(1.0f, 0.80f, 0.52f, 1.0f);
                }
                if (GraphNode *mix = findNode(n_mix))
                {
                    mix->mode = 2; // Additive Glow
                    mix->params = Math::Vec4(0.32f, 2.0f, 0.0f, 0.0f);
                }

                addLink(n_shd, 0, n_scn, 0);
                addLink(n_scn, 0, n_blm, 0);
                addLink(n_scn, 0, n_cmp, 0);
                addLink(n_blm, 0, n_cmp, 2);
                addLink(n_cmp, 0, n_mix, 0);
                addLink(n_cmp, 0, n_blr, 0);
                addLink(n_blr, 0, n_grd, 0);
                addLink(n_grd, 0, n_mix, 1);
                addLink(n_mix, 0, n_out, 0);
            }
            else if (preset == PipelinePreset::CameraEffects)
            {
                const auto scene = addNode(GraphNodeKind::ScenePass, {20, 40});
                const auto reflection = addNode(GraphNodeKind::ScreenReflection, {265, 40});
                const auto focus = addNode(GraphNodeKind::DepthOfField, {510, 150});
                const auto composite = addNode(GraphNodeKind::HdrComposite, {755, 150});
                const auto lut = addNode(GraphNodeKind::ColorLut, {1000, 150});
                const auto aa = addNode(GraphNodeKind::FXAA, {1245, 150});
                const auto output = addNode(GraphNodeKind::ViewportOutput, {1490, 150});
                findNode(output)->mode = 1;
                addLink(scene, 0, reflection, 0);
                addLink(scene, 1, reflection, 1);
                addLink(reflection, 0, focus, 0);
                addLink(scene, 1, focus, 1);
                addLink(focus, 0, composite, 0);
                addLink(composite, 0, lut, 0);
                addLink(lut, 0, aa, 0);
                addLink(aa, 0, output, 0);
            }
            else if (preset == PipelinePreset::MaterialGlow)
            {
                const auto scene = addNode(GraphNodeKind::ScenePass, {20.f, 40.f});
                const auto bloom = addNode(GraphNodeKind::Bloom, {265.f, 170.f});
                const auto composite = addNode(GraphNodeKind::HdrComposite, {510.f, 40.f});
                const auto output = addNode(GraphNodeKind::ViewportOutput, {755.f, 40.f});
                findNode(bloom)->params = Math::Vec4(.5f, .2f, .8f, 1.f);
                findNode(composite)->params = Math::Vec4(1.1f, .6f, 0.f, 0.f);
                addLink(scene, 0, composite, 0);
                addLink(scene, 0, bloom, 0);
                addLink(bloom, 0, composite, 2);
                addLink(composite, 0, output, 0);
            }
            else // RetroCyberCrt
            {
                const uint32_t n_scn = addNode(GraphNodeKind::ScenePass, Math::Vec2(40.0f, 110.0f));
                const uint32_t n_blm = addNode(GraphNodeKind::Bloom, Math::Vec2(280.0f, 225.0f));
                const uint32_t n_cmp = addNode(GraphNodeKind::HdrComposite, Math::Vec2(520.0f, 110.0f));
                const uint32_t n_pix = addNode(GraphNodeKind::StylizedFX, Math::Vec2(765.0f, 110.0f));
                const uint32_t n_crt = addNode(GraphNodeKind::StylizedFX, Math::Vec2(1000.0f, 110.0f));
                const uint32_t n_chr = addNode(GraphNodeKind::ChromaticAberration, Math::Vec2(1235.0f, 110.0f));
                const uint32_t n_out = addNode(GraphNodeKind::ViewportOutput, Math::Vec2(1470.0f, 120.0f));

                if (GraphNode *pix = findNode(n_pix)) { pix->title = "Pixelate Mosaic"; pix->mode = 0; pix->params = Math::Vec4(1.0f, 3.0f, 0.0f, 0.0f); }
                if (GraphNode *crt = findNode(n_crt)) { crt->title = "CRT Scanlines"; crt->mode = 2; crt->params = Math::Vec4(0.32f, 3.0f, 0.0f, 0.0f); }
                if (GraphNode *chr = findNode(n_chr)) { chr->params = Math::Vec4(1.0f, 2.2f, 0.0f, 0.0f); }

                addLink(n_scn, 0, n_blm, 0);
                addLink(n_scn, 0, n_cmp, 0);
                addLink(n_blm, 0, n_cmp, 2);
                addLink(n_cmp, 0, n_pix, 0);
                addLink(n_pix, 0, n_crt, 0);
                addLink(n_crt, 0, n_chr, 0);
                addLink(n_chr, 0, n_out, 0);
            }

            compile();
        }

        std::string PipelineGraph::saveToJson(int indent) const
        {
            Json doc;
            doc["name"] = name_;
            doc["version"] = 1;
            doc["solo_node"] = solo_node_id_;

            Json jnodes = Json::array();
            for (const GraphNode &n : nodes_)
            {
                const GraphNodeSpec &spec = nodeSpec(n.kind);
                jnodes.push_back(Json{
                    {"id", n.id},
                    {"type", spec.type_id},
                    {"title", n.title},
                    {"pos", {n.pos.x, n.pos.y}},
                    {"enabled", n.enabled},
                    {"scene_layers", n.scene_layers},
                    {"mode", n.mode},
                    {"params", {n.params.x, n.params.y, n.params.z, n.params.w}},
                    {"tint", {n.tint.r, n.tint.g, n.tint.b, n.tint.a}}
                });
                if (!n.asset.empty()) jnodes.back()["asset"] = n.asset;
            }
            doc["nodes"] = std::move(jnodes);

            Json jlinks = Json::array();
            for (const GraphLink &l : links_)
            {
                jlinks.push_back(Json{
                    {"id", l.id},
                    {"from_node", l.from_node},
                    {"from_slot", l.from_slot},
                    {"to_node", l.to_node},
                    {"to_slot", l.to_slot}
                });
            }
            doc["links"] = std::move(jlinks);
            return doc.dump(indent);
        }

        bool PipelineGraph::loadFromJson(const std::string &json_text, std::string *error_out, bool draft)
        {
            Json doc;
            try
            {
                doc = Json::parse(json_text);
            }
            catch (const std::exception &ex)
            {
                if (error_out) *error_out = std::string("Pipeline JSON parse error: ") + ex.what();
                return false;
            }
            if (!doc.is_object() || !doc.contains("nodes") || !doc["nodes"].is_array())
            {
                if (error_out) *error_out = "Invalid pipeline JSON: missing 'nodes' array";
                return false;
            }

            clear();
            if (doc.contains("name") && doc["name"].is_string())
                name_ = doc["name"].get<std::string>();

            uint32_t max_nid = 0;
            for (const Json &jn : doc["nodes"])
            {
                GraphNodeKind kind;
                if (!jn.contains("type") || !jn["type"].is_string() ||
                    !nodeKindFromId(jn["type"].get<std::string>(), kind))
                {
                    if (error_out) *error_out = "Invalid or unknown pipeline node type";
                    return false;
                }
                GraphNode n;
                n.id = jn.value("id", next_node_id_++);
                if (!n.id || n.id == UINT32_MAX || findNode(n.id))
                {
                    if (error_out) *error_out = "Invalid or duplicate pipeline node ID";
                    return false;
                }
                max_nid = std::max(max_nid, n.id);
                n.kind = kind;
                applyDefaultNodeParams(n);
                n.asset = jn.value("asset", std::string{});
                n.title = jn.value("title", std::string(nodeSpec(kind).display_name));
                n.enabled = jn.value("enabled", true);
                n.scene_layers = jn.value("scene_layers", uint32_t(AllSceneLayers));
                n.mode = jn.value("mode", n.mode);
                if (jn.contains("pos") && jn["pos"].is_array() && jn["pos"].size() >= 2)
                    n.pos = Math::Vec2(jn["pos"][0].get<float>(), jn["pos"][1].get<float>());
                else
                    n.pos = Math::Vec2(30.f + 220.f * float(nodes_.size() % 4),
                                       50.f + 240.f * float(nodes_.size() / 4));
                if (jn.contains("params") && jn["params"].is_array() && jn["params"].size() >= 4)
                    n.params = Math::Vec4(jn["params"][0].get<float>(), jn["params"][1].get<float>(),
                                          jn["params"][2].get<float>(), jn["params"][3].get<float>());
                if (jn.contains("tint") && jn["tint"].is_array() && jn["tint"].size() >= 3)
                    n.tint = Math::Color(jn["tint"][0].get<float>(), jn["tint"][1].get<float>(),
                                         jn["tint"][2].get<float>(),
                                         jn["tint"].size() > 3 ? jn["tint"][3].get<float>() : 1.0f);
                nodes_.push_back(std::move(n));
            }
            next_node_id_ = std::max(next_node_id_, max_nid + 1);

            if (doc.contains("links") && doc["links"].is_array())
            {
                for (const Json &jl : doc["links"])
                {
                    if (!jl.is_object())
                    {
                        if (error_out) *error_out = "Invalid pipeline link";
                        return false;
                    }
                    if (!addLink(jl.value("from_node", 0u), jl.value("from_slot", 0u),
                                 jl.value("to_node", 0u), jl.value("to_slot", 0u), error_out))
                        return false;
                }
            }
            if (draft) { markDirty(); return true; }
            solo_node_id_ = doc.value("solo_node", 0u);
            return compile(error_out);
        }

        bool PipelineGraph::saveToFile(const std::string &path, std::string *error_out) const
        {
            auto saved = *this;
            saved.setSoloNode(0);
            if (!saved.compile(error_out)) return false;
            const std::string text = saved.saveToJson(2);
            std::ofstream fp(path, std::ios::binary | std::ios::trunc);
            if (!fp.is_open())
            {
                if (error_out) *error_out = "Cannot open file for writing: " + path;
                return false;
            }
            fp.write(text.data(), (std::streamsize)text.size());
            fp.close();
            return fp.good();
        }

        bool PipelineGraph::loadFromFile(const std::string &path, std::string *error_out)
        {
            std::string text;
            if (!ResourceIO::readFileText(path, text))
            {
                if (error_out) *error_out = "Cannot read file: " + path;
                return false;
            }
            return loadFromJson(text, error_out);
        }
    } // namespace Render
} // namespace Genesis
