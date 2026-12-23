#include "editor/ui/editor_app.hpp"
#include "editor/bridge/rhi_report.hpp"
#include "editor/ui/editor_theme.hpp"
#include "assets/asset_pipeline.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>

namespace Genesis::Editor
{
    namespace
    {
        void supportLabel(RHI::Support level)
        {
            const auto color = level == RHI::Support::Full ? Theme::kSuccess :
                               level == RHI::Support::Degraded ? Theme::kWarning : IM_COL32(251, 120, 120, 255);
            ImGui::TextColored(Theme::vec4(color), "%s", RHI::supportName(level));
        }

        const char *diagnosis(const RHI::DeviceInfo &device, const RHI::Feature &feature)
        {
            if (RHI::translationLimited(device, feature)) return "MoltenVK limit";
            switch (feature.cause)
            {
            case RHI::Cause::None: return RHI::implementationName(feature.implementation);
            case RHI::Cause::ApiLimited: return "API limit";
            case RHI::Cause::DriverLimited: return "Driver limit";
            case RHI::Cause::HardwareUnsupported: return "Hardware limit";
            case RHI::Cause::EngineMissing: return "Engine missing";
            case RHI::Cause::NotEnabled: return "Not enabled";
            case RHI::Cause::SceneInput: return "Scene input";
            case RHI::Cause::RuntimeFailure: return "Runtime error";
            case RHI::Cause::Unknown: return "Unknown";
            }
            return "Unknown";
        }

        void routeRow(const RHI::DeviceInfo &device, const RHI::Feature &feature, const char *reason, uint32_t node = 0)
        {
            ImGui::PushID(feature.id);
            ImGui::PushID(int(node));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            constexpr auto flags = ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_SpanAvailWidth;
            bool details = node ? ImGui::TreeNodeEx("##probe", flags, "#%u  %s", node, feature.label) :
                                  ImGui::TreeNodeEx("##probe", flags, "%s", feature.label);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\nClick for probe details", feature.label);
            ImGui::TableNextColumn();
            supportLabel(feature.support);
            ImGui::TableNextColumn();
            ImGui::TextWrapped("%s", diagnosis(device, feature));
            if (ImGui::IsItemHovered() && RHI::translationLimited(device, feature))
                ImGui::SetTooltip("This MoltenVK driver does not expose the required Vulkan extension.\nNative Metal support may differ.");
            ImGui::TableNextColumn();
            if (feature.implementation == RHI::Implementation::None) ImGui::TextDisabled("-");
            else ImGui::TextWrapped("%s", feature.path);
            ImGui::TableNextColumn();
            if (*reason) ImGui::TextWrapped("%s", reason);
            else ImGui::TextDisabled("-");
            if (details)
            {
                ImGui::TextColored(Theme::vec4(Theme::kAccentBright), "Implementation");
                ImGui::TextWrapped("%s", RHI::implementationName(feature.implementation));
                if (*feature.prerequisite.evidence)
                {
                    ImGui::TextColored(Theme::vec4(Theme::kAccentBright), "Prerequisite");
                    ImGui::TextWrapped("%s (%s)", feature.prerequisite.evidence, RHI::probeName(feature.prerequisite.state));
                }
                else ImGui::TextDisabled("No device probe recorded");
            }
            ImGui::PopID();
            ImGui::PopID();
        }

        bool beginRoutes(const char *name)
        {
            if (!ImGui::BeginTable(name, 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                                   ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingStretchProp)) return false;
            ImGui::TableSetupColumn("Feature", ImGuiTableColumnFlags_WidthStretch, 23);
            ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthStretch, 12);
            ImGui::TableSetupColumn("Diagnosis", ImGuiTableColumnFlags_WidthStretch, 16);
            ImGui::TableSetupColumn("Path", ImGuiTableColumnFlags_WidthStretch, 15);
            ImGui::TableSetupColumn("Reason", ImGuiTableColumnFlags_WidthStretch, 34);
            ImGui::TableHeadersRow();
            return true;
        }

        const char *const *parameterLabels(Render::GraphNodeKind kind)
        {
            using K = Render::GraphNodeKind;
            static const char *shadow[] = {"Strength", "PCF radius", "Bias (1e-3)", "Normal bias"};
            static const char *scene[] = {"Skybox", "Environment", "IBL", nullptr};
            static const char *ao[] = {"Radius", "Intensity", "Power", "Blur radius"};
            static const char *bloom[] = {"Threshold", "Knee", "Intensity", "Blur radius"};
            static const char *hdr[] = {"Exposure", "Bloom weight", "AO weight", "Vignette"};
            static const char *grade[] = {"Strength", "Saturation", "Vignette", nullptr};
            static const char *blend[] = {"Factor", "Line width", nullptr};
            static const char *effect[] = {"Strength", "Radius / levels", nullptr};
            static const char *splat[] = {"Size", "Opacity", "Max radius", nullptr};
            static const char *gamma[] = {"Gamma", nullptr};
            static const char *taa[] = {"History blend", "Variance gamma", "Sharpen", nullptr};
            switch (kind)
            {
            case K::DirectionalShadow: return shadow;
            case K::ScenePass: return scene;
            case K::SSAO: return ao;
            case K::Bloom: return bloom;
            case K::HdrComposite: return hdr;
            case K::ColorGrade: return grade;
            case K::TwoWayBlend: return blend;
            case K::GaussianSplats: return splat;
            case K::ViewportOutput: return gamma;
            case K::TAA: return taa;
            case K::PostProcess: case K::GaussianBlur: case K::SobelEdge:
            case K::ChromaticAberration: case K::StylizedFX: return effect;
            default: return nullptr;
            }
        }
    }
    void EditorApp::drawRhiDiagnostics()
    {
        const auto &d = engine_.device()->info();
        const auto &rs = engine_.render();
        const auto &frame = rs.stats();
        ImGui::SameLine();
        ImGui::Checkbox("Issues only", &rhi_issues_only_);
        ImGui::SameLine();
        if (ImGui::Button("Copy JSON")) ImGui::SetClipboardText(rhiReport(engine_, rhi_features_).dump(2).c_str());
        ImGui::BeginChild("##rhi_details");
        ImGui::TextColored(Theme::vec4(Theme::kAccentBright), "%s   /   %s", RHI::backendTypeName(d.backend), d.device_name.c_str());
        if (d.backend == RHI::BackendType::Vulkan)
        {
            const auto &vk = d.vulkan;
            auto known = [](const std::string &s) { return s.empty() ? "unknown" : s.c_str(); };
            ImGui::TextWrapped("Driver   %s  %s", known(vk.driver_name), vk.driver_info.c_str());
            if (vk.moltenvk)
                ImGui::TextWrapped("Loaded image   %s", known(vk.driver_path));
            ImGui::TextWrapped("Vulkan API   |   Loader %s   |   Requested %s   |   Device (instance) %s   |   Effective %s",
                               known(vk.loader_api), known(vk.requested_api), known(d.api_version), known(vk.effective_api));
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Device API is reported for this instance. The requested API can limit the reported version.");
            const auto &p = d.probes;
            const auto mode = p.vulkan_enabled;
            if (p.vulkan_query_only) ImGui::TextDisabled("Diagnostic mode: TraceRays and indirect dispatch disabled");
            ImGui::TextWrapped("Logical device   |   Ray Query %s   |   TraceRays %s   |   Indirect %s",
                               mode.query ? "on" : "off", mode.pipeline ? "on" : "off", mode.indirect ? "on" : "off");
            ImGui::TextWrapped("RT prerequisites   |   %s   |   %s",
                               vk.moltenvk && p.rt_dependencies.missing_extension ? "MoltenVK limit" : RHI::probeName(p.rt_dependencies.state),
                               p.rt_dependencies.evidence);
        }
        else ImGui::TextWrapped("%s   |   %s   |   Frames in flight %u   |   Max texture %u",
                                d.api_version.c_str(), RHI::pixelFormatName(d.depth_format), d.frames_in_flight, d.max_texture_size);
        if (ImGui::TreeNode("Device limits and flags"))
        {
            if (d.backend == RHI::BackendType::Vulkan)
                ImGui::TextWrapped("%s   |   Frames in flight %u   |   Max texture %u   |   Raw driver version %u",
                                   RHI::pixelFormatName(d.depth_format), d.frames_in_flight, d.max_texture_size, d.vulkan.driver_version_raw);
            ImGui::TextWrapped("Texture units %u   |   Uniform bindings %u   |   UBO range %llu B   |   Alignment %llu B   |   Push %u B",
                d.max_texture_image_units, d.max_uniform_buffer_bindings, (unsigned long long)d.max_uniform_buffer_range,
                (unsigned long long)d.min_uniform_buffer_offset_alignment, d.max_push_constant_size);
            ImGui::TextWrapped("Clip depth %s   |   Present row 0 at %s   |   Multisample %s   |   sRGB %s   |   Geometry %s   |   Tessellation %s",
                d.clip_depth_zero_to_one ? "[0,1]" : "[-1,1]", d.present_row0_top ? "top" : "bottom",
                d.supports_multisample ? "yes" : "no", d.supports_srgb_framebuffer ? "yes" : "no",
                d.supports_geometry_shader ? "yes" : "no", d.supports_tessellation ? "yes" : "no");
            ImGui::TreePop();
        }
        ImGui::Separator();
        ImGui::Text("Frame %llu   |   Requested %s   |   Executed %s", (unsigned long long)frame.frame_index,
                    frame.requested_pipeline, frame.effective_pipeline);
        if (!frame.pipeline_fallback.empty())
            ImGui::TextColored(Theme::vec4(Theme::kWarning), "%s", frame.pipeline_fallback.c_str());
        const bool hasIssues = std::any_of(rs.passRoutes().begin(), rs.passRoutes().end(), [](const auto &r) {
            return r.feature.support != RHI::Support::Full;
        });
        if (rs.passRoutes().empty())
            ImGui::TextDisabled("No ray or splat source ran in this frame.");
        else if (rhi_issues_only_ && !hasIssues)
            ImGui::TextDisabled("No issues in the recorded sources.");
        else if (beginRoutes("##executed"))
        {
            for (const auto &r : rs.passRoutes())
                if (!rhi_issues_only_ || r.feature.support != RHI::Support::Full)
                    routeRow(d, r.feature, r.reason(), r.node);
            ImGui::EndTable();
        }
        ImGui::Spacing();
        ImGui::TextColored(Theme::vec4(Theme::kAccentBright), "Device capabilities");
        ImGui::SameLine();
        ImGui::TextDisabled("Expand a feature to inspect its prerequisites");
        if (beginRoutes("##capabilities"))
        {
            for (const auto &feature : rhi_features_)
                if (!rhi_issues_only_ || feature.support != RHI::Support::Full)
                    routeRow(d, feature, feature.reason);
            ImGui::EndTable();
        }
        ImGui::EndChild();
    }

    void EditorApp::drawPipelineGraphCanvas(ImVec2 avail_size)
    {
        auto &pg = engine_.render().pipelineGraph();
        auto &rsettings = engine_.render().settings();

        using namespace Render;
        int path = rsettings.pipeline_mode == PipelineMode::Custom ? 3 :
                   rsettings.use_pipeline_graph ? 2 : rsettings.framegraph ? 1 : 0;
        ImGui::SetNextItemWidth(166);
        if (ImGui::Combo("Render path", &path, "Forward\0FrameGraph\0Visual graph\0Custom buffers\0"))
        {
            rsettings.pipeline_mode = path == 3 ? PipelineMode::Custom : PipelineMode::Forward;
            rsettings.framegraph = path == 1;
            rsettings.use_pipeline_graph = path == 2;
            pg_selected_preview_ = -1;
            pg_output_node_ = 0;
            undo_redo_.markExplicitDirty();
        }
        if (avail_size.x >= 532.f) ImGui::SameLine();
        if (ImGui::Checkbox("RHI", &pg_show_rhi_)) pg_profiler_ = pg_regression_ = false;
        ImGui::SameLine();
        if (ImGui::Checkbox("Profiler", &pg_profiler_))
        {
            pg_show_rhi_ = pg_regression_ = false;
            engine_.render().inspectPasses(false);
            if (pg_profiler_ && !history_.pinned && !history_.slow.empty())
                history_.pinned = history_.slow.back();
        }
        ImGui::SameLine();
        if (ImGui::Checkbox("Regression", &pg_regression_))
        {
            pg_show_rhi_ = pg_profiler_ = false;
            engine_.render().inspectPasses(false);
            engine_.render().inspectRoutes(export_rhi_);
        }
        if (pg_regression_)
        {
            regression_.draw(engine_, current_scene_path_, asset_root_, undo_redo_.isDirty());
            return;
        }
        if (pg_profiler_)
        {
            drawFrameProfiler();
            return;
        }
        if (pg_show_rhi_)
        {
            drawRhiDiagnostics();
            return;
        }
        if (path == 2)
        {
            ImGui::SameLine();
            if (ImGui::Checkbox("Pass inspector", &pg_show_passes_)) pg_output_node_ = 0;
            if (!pg_show_passes_)
            {
                ImGui::SameLine();
                ImGui::Checkbox("Thumbnails", &pg_thumbnails_);
            }
        }
        const auto &previews = engine_.render().passPreviews();
        if (!engine_.render().stats().pipeline_fallback.empty())
            ImGui::TextWrapped("Forward fallback: %s", engine_.render().stats().pipeline_fallback.c_str());
        if (!engine_.render().pipelineSourceError().empty())
            ImGui::TextWrapped("%s", engine_.render().pipelineSourceError().c_str());
        auto displayPreview = [](const PassPreview &item, float width)
        {
            if (item.thumbnail && item.thumbnail->valid())
                ImGui::Image((ImTextureID)item.thumbnail->color(),
                    ImVec2(width, width * item.height / std::max(1u, item.width)), ImVec2(0,1), ImVec2(1,0));
        };
        if (path != 2)
        {
            if (path == 1)
            {
                bool shadows = rsettings.shadows_enabled && rsettings.fg_shadows;
                bool changed = ImGui::Checkbox("Shadows", &shadows);
                if (changed) rsettings.shadows_enabled = rsettings.fg_shadows = shadows;
                ImGui::SameLine(); changed |= ImGui::Checkbox("AO", &rsettings.fg_ssao);
                ImGui::SameLine(); changed |= ImGui::Checkbox("Bloom", &rsettings.fg_bloom);
                if (changed) undo_redo_.markExplicitDirty();
            }
            if (path == 0)
            {
                if (ImGui::BeginCombo("Post effect", postEffectName(rsettings.post_effect)))
                {
                    for (unsigned i = 0; i < unsigned(PostEffect::Count); ++i)
                        if (ImGui::Selectable(postEffectName(PostEffect(i)), rsettings.post_effect == PostEffect(i)))
                        {
                            rsettings.post_effect = PostEffect(i);
                            undo_redo_.markExplicitDirty();
                        }
                    ImGui::EndCombo();
                }
            }
        }
        if (ImGui::CollapsingHeader("Virtual textures / Streaming"))
        {
            const auto &v = engine_.render().stats().streaming;
            int budget = int(rsettings.vt_budget);
            if (ImGui::SliderInt("Pages / frame", &budget, 0, 8))
            {
                rsettings.vt_budget = uint32_t(budget);
                undo_redo_.markExplicitDirty();
            }
            if (ImGui::Checkbox("Show page borders", &rsettings.vt_borders))
                undo_redo_.markExplicitDirty();
            ImGui::Text("Visible atlases %u   Resident %u/%u   Coarsest target mip %u",
                        v.textures, v.resident, v.capacity, v.mip);
            ImGui::Text("Requested %u   Pending %u   Uploaded %u (%u KiB)",
                        v.wanted, v.pending, v.uploaded, v.upload_bytes / 1024);
            ImGui::Text("Evicted %llu   Failed %u", (unsigned long long)v.evicted, v.failed);
            ImGui::TextDisabled("Use a .gvt base color. Zero pauses new detail uploads.");
        }
        if (ImGui::CollapsingHeader("DDGI / Volumetric clouds & fog"))
        {
            const auto &a = engine_.render().stats().atmosphere;
            auto &s = rsettings;
            bool changed = ImGui::Checkbox("DDGI", &s.ddgi);
            ImGui::SameLine();
            changed |= ImGui::Checkbox("Clouds", &s.volume_clouds);
            ImGui::SameLine();
            changed |= ImGui::Checkbox("Fog", &s.volume_fog);
            if (s.ddgi)
            {
                changed |= ImGui::SliderFloat("Bounce strength", &s.ddgi_strength, 0.f, 5.f);
                changed |= ImGui::DragFloat3("Probe center", &s.probe_center.x, .1f);
                changed |= ImGui::SliderFloat("Probe spacing", &s.probe_spacing, .5f, 12.f);
                int budget = int(s.probe_budget);
                if (ImGui::SliderInt("Probes / frame", &budget, 1, 36))
                {
                    s.probe_budget = uint32_t(budget);
                    changed = true;
                }
                ImGui::TextDisabled("CPU BVH  %u/108 probes   %u updated   %u + %u rays   %.2f ms",
                                    a.probes, a.updated, a.rays, a.shadow_rays, a.cpu_ms);
                ImGui::TextDisabled("%u instances   %u skipped   %u new BLAS", a.instances, a.skipped, a.builds);
            }
            if (s.volume_clouds)
            {
                changed |= ImGui::SliderFloat("Cloud coverage", &s.cloud_cover, 0.f, 1.f);
                changed |= ImGui::DragFloat("Cloud base", &s.cloud_base, .1f, -100.f, 500.f);
                changed |= ImGui::SliderFloat("Wind", &s.cloud_speed, -1.f, 1.f);
            }
            if (s.volume_fog)
            {
                changed |= ImGui::SliderFloat("Fog density", &s.fog_density, 0.f, .25f);
                changed |= ImGui::DragFloat("Fog height", &s.fog_height, .1f, -100.f, 100.f);
            }
            if (s.volume_clouds || s.volume_fog)
            {
                int steps = int(s.volume_steps);
                if (ImGui::SliderInt("Volume steps", &steps, 6, 40))
                {
                    s.volume_steps = uint32_t(steps);
                    changed = true;
                }
            }
            if (!a.active && (s.ddgi || s.volume_clouds || s.volume_fog))
                ImGui::TextDisabled("Inactive. Check main scene output, depth and nonzero strengths.");
            if (changed) undo_redo_.markExplicitDirty();
        }
        if (ImGui::CollapsingHeader("TAA / CSM Shadows / Forward+", ImGuiTreeNodeFlags_DefaultOpen))
        {
            const auto &rstats = engine_.render().stats();
            bool p13_changed = false;
            // CSM Shadows
            bool sh_en = rsettings.shadows_enabled;
            if (ImGui::Checkbox("CSM Shadows", &sh_en))
            {
                rsettings.shadows_enabled = sh_en;
                if (sh_en) rsettings.fg_shadows = true;
                p13_changed = true;
            }
            ImGui::SameLine();
            int cascades = (int)std::clamp(rsettings.shadow_cascades, 1u, 4u);
            ImGui::SetNextItemWidth(74.f);
            if (ImGui::SliderInt("Cascades", &cascades, 1, 4))
            {
                rsettings.shadow_cascades = (uint32_t)cascades;
                p13_changed = true;
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(78.f);
            if (ImGui::DragFloat("Max dist", &rsettings.shadow_max_distance, 1.0f, 10.0f, 300.0f, "%.0fm"))
                p13_changed = true;
            ImGui::SameLine();
            if (ImGui::Checkbox("Cascade tint", &rsettings.shadow_debug_cascades))
                p13_changed = true;

            // Forward+ Tiled Lighting
            if (ImGui::Checkbox("Forward+", &rsettings.forward_plus_enabled))
                p13_changed = true;
            ImGui::SameLine();
            static constexpr uint32_t kTileSizes[] = {8, 16, 32, 64};
            int tile_idx = 1;
            for (int ti = 0; ti < 4; ++ti)
                if (rsettings.forward_plus_tile_size == kTileSizes[ti]) tile_idx = ti;
            ImGui::SetNextItemWidth(74.f);
            if (ImGui::Combo("Tile", &tile_idx, "8px\0 16px\0 32px\0 64px\0"))
            {
                rsettings.forward_plus_tile_size = kTileSizes[tile_idx];
                p13_changed = true;
            }
            ImGui::SameLine();
            if (ImGui::Checkbox("Tile heatmap", &rsettings.forward_plus_debug_heatmap))
                p13_changed = true;
            ImGui::SameLine();
            ImGui::TextDisabled("Lights:%u (local:%u) Grid:%ux%u Max/tile:%u Avg:%.1f",
                                rstats.active_lights, rstats.fp_local_lights,
                                rstats.fp_tiles_x, rstats.fp_tiles_y,
                                rstats.fp_max_lights_per_tile, rstats.fp_avg_lights_per_tile);

            // Temporal AA
            if (ImGui::Checkbox("TAA", &rsettings.taa_enabled))
            {
                engine_.render().resetTaaHistory();
                p13_changed = true;
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(74.f);
            if (ImGui::SliderFloat("Blend", &rsettings.taa_blend, 0.0f, 0.96f, "%.2f"))
                p13_changed = true;
            ImGui::SameLine();
            ImGui::SetNextItemWidth(74.f);
            if (ImGui::SliderFloat("Clamp", &rsettings.taa_variance_gamma, 0.5f, 3.0f, "%.2f"))
                p13_changed = true;
            ImGui::SameLine();
            ImGui::SetNextItemWidth(74.f);
            if (ImGui::SliderFloat("Sharpen", &rsettings.taa_sharpen, 0.0f, 0.5f, "%.2f"))
                p13_changed = true;
            ImGui::SameLine();
            if (ImGui::SmallButton("Reset TAA"))
                engine_.render().resetTaaHistory();
            ImGui::SameLine();
            ImGui::TextDisabled("History:%u", rstats.taa_history_frames);
            if (p13_changed) undo_redo_.markExplicitDirty();
        }
        if (ImGui::CollapsingHeader("GPU Driven / Indirect Culling", ImGuiTreeNodeFlags_DefaultOpen))
        {
            const auto &rstats = engine_.render().stats();
            bool p15_changed = false;
            if (ImGui::Checkbox("GPU Driven", &rsettings.gpu_driven_enabled))
                p15_changed = true;
            ImGui::SameLine();
            if (ImGui::Checkbox("GPU Frustum Cull", &rsettings.gpu_cull_enabled))
                p15_changed = true;
            ImGui::SameLine();
            if (ImGui::Checkbox("Freeze Cull Frustum", &rsettings.gpu_cull_freeze_camera))
            {
                if (!rsettings.gpu_cull_freeze_camera) engine_.render().resetFrozenCullFrustum();
                p15_changed = true;
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(90.f);
            if (ImGui::DragFloat("Max Dist", &rsettings.gpu_cull_max_distance, 1.0f, 0.0f, 500.0f,
                                 rsettings.gpu_cull_max_distance <= 0.0f ? "Off" : "%.0fm"))
                p15_changed = true;
            ImGui::SameLine();
            int min_batch = (int)std::clamp(rsettings.gpu_driven_min_batch, 1u, 64u);
            ImGui::SetNextItemWidth(66.f);
            if (ImGui::SliderInt("Min Batch", &min_batch, 1, 16))
            {
                rsettings.gpu_driven_min_batch = (uint32_t)min_batch;
                p15_changed = true;
            }
            ImGui::TextDisabled("Path:%s  Batches:%u  Submitted:%u  Visible:%u  Culled:%u  IndirectDraws:%u (+Shadow:%u)  TotalDraws:%u",
                                rstats.gpu_driven_path ? rstats.gpu_driven_path : "off",
                                rstats.gpu_driven_batches,
                                rstats.gpu_driven_submitted_instances,
                                rstats.gpu_driven_visible_instances,
                                rstats.gpu_driven_culled_instances,
                                rstats.gpu_driven_indirect_draws,
                                rstats.gpu_driven_shadow_indirect_draws,
                                rstats.draw_calls);
            if (ImGui::Checkbox("Async Compute", &rsettings.async_compute)) p15_changed = true;
            const auto &q = rstats.cull_queue;
            ImGui::SameLine();
            ImGui::Text("Cull queue: %s   Async dispatches: %u / %u   Submits: %u   GPU waits: %u",
                        q.path, q.async_dispatches, q.dispatches, q.submissions, q.submissions);
            ImGui::TextWrapped("%s", q.reason);
            if (p15_changed) undo_redo_.markExplicitDirty();
        }
        if (ImGui::CollapsingHeader("Scene resolution / VRS", ImGuiTreeNodeFlags_DefaultOpen))
        {
            const auto &frame = engine_.render().stats();
            bool changed = ImGui::Checkbox("Variable rate shading", &rsettings.vrs_enabled);
            ImGui::SameLine();
            ImGui::Text("Opaque path: %s", frame.vrs.path);
            if (frame.vrs.active)
                ImGui::TextDisabled("Raster storage %u x %u", frame.vrs.physical_width, frame.vrs.physical_height);
            const auto preset = engine_.config().resolution_preset;
            bool inherit = rsettings.inheritsResolution(preset);
            if (ImGui::Checkbox("Use Player resolution defaults", &inherit))
            {
                if (inherit) rsettings.setResolutionDefaults(preset, false);
                else rsettings.resolution_authored = true;
                changed = true;
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Inherit the export preset on mobile. Editing the scale or mode pins it to this scene.");
            bool edited = ImGui::Checkbox("Dynamic resolution", &rsettings.dynamic_resolution);
            ImGui::SetNextItemWidth(140.f);
            edited |= ImGui::SliderFloat(rsettings.dynamic_resolution ? "Scale ceiling" : "Scene scale",
                                         &rsettings.render_scale, 0.5f, 1.f, "%.2f");
            if (edited) rsettings.resolution_authored = changed = true;
            if (rsettings.dynamic_resolution)
            {
                ImGui::SetNextItemWidth(140.f);
                changed |= ImGui::SliderFloat("Scale floor", &rsettings.min_render_scale, 0.5f, rsettings.render_scale, "%.2f");
                ImGui::SetNextItemWidth(140.f);
                changed |= ImGui::SliderFloat("GPU budget", &rsettings.target_gpu_ms, 0.25f, 100.f, "%.2f ms");
                ImGui::Text("Timing: %s  %.2f ms", frame.resolution_source, frame.resolution_ms);
            }
            if (frame.editor_skipped_main)
                ImGui::TextDisabled("Main camera skipped. Open Game to inspect resolution.");
            else
                ImGui::Text("Scene %u x %u  ->  Output %u x %u", frame.scene_width, frame.scene_height,
                            frame.output_width, frame.output_height);
            if (changed) undo_redo_.markExplicitDirty();
        }
        if (ImGui::CollapsingHeader("Mesh / Task Shader (Meshlets)", ImGuiTreeNodeFlags_DefaultOpen))
        {
            const auto &rstats = engine_.render().stats();
            bool p16_changed = false;
            if (ImGui::Checkbox("Mesh Shader", &rsettings.mesh_shader_enabled))
                p16_changed = true;
            ImGui::SameLine();
            if (ImGui::Checkbox("Frustum Cull##m", &rsettings.meshlet_frustum_cull))
                p16_changed = true;
            ImGui::SameLine();
            if (ImGui::Checkbox("Cone Cull", &rsettings.meshlet_cone_cull))
                p16_changed = true;
            ImGui::SameLine();
            if (ImGui::Checkbox("Freeze Cull##m", &rsettings.meshlet_freeze_cull))
            {
                if (!rsettings.meshlet_freeze_cull) engine_.render().resetFrozenMeshletCull();
                p16_changed = true;
            }
            ImGui::SameLine();
            int dbg_mode = (int)std::clamp(rsettings.meshlet_debug_mode, 0u, 2u);
            ImGui::SetNextItemWidth(130.f);
            if (ImGui::Combo("View##meshlet", &dbg_mode, "PBR Shaded\0Meshlet Clusters\0Normal Cone Heat\0"))
            {
                rsettings.meshlet_debug_mode = (uint32_t)dbg_mode;
                p16_changed = true;
            }
            ImGui::TextDisabled("Path:%s  Meshlets:%u  Visible:%u  FrustumCulled:%u  ConeCulled:%u  Draws:%u",
                                rstats.meshlet_path ? rstats.meshlet_path : "off",
                                rstats.meshlet_total,
                                rstats.meshlet_visible,
                                rstats.meshlet_frustum_culled,
                                rstats.meshlet_cone_culled,
                                rstats.meshlet_draws);
            if (p16_changed) undo_redo_.markExplicitDirty();
        }
        if (pg_show_passes_ || path != 2)
        {
            if (pg_output_node_)
            {
                pg_selected_preview_ = -1;
                for (size_t i = 0; i < previews.size(); ++i)
                    if (previews[i].node == pg_output_node_ && previews[i].depth == pg_output_depth_)
                        pg_selected_preview_ = int(i);
            }
            else if (!previews.empty() && (pg_selected_preview_ < 0 || size_t(pg_selected_preview_) >= previews.size()))
                pg_selected_preview_ = int(previews.size() - 1);
            float width = ImGui::GetContentRegionAvail().x;
            ImGui::BeginChild("##pass_list", ImVec2(std::min(width * 0.45f, 310.f), 0), true);
            for (size_t i = 0; i < previews.size(); ++i)
            {
                const auto &item = previews[i];
                ImGui::PushID(int(i));
                std::string label = item.pass;
                if (item.depth) label += " / Depth";
                if (ImGui::Selectable(label.c_str(), pg_selected_preview_ == int(i)))
                {
                    pg_output_node_ = 0;
                    pg_selected_preview_ = int(i);
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", item.attachment.c_str());
                ImGui::PopID();
            }
            ImGui::EndChild();
            ImGui::SameLine();
            ImGui::BeginChild("##pass_image");
            if (pg_selected_preview_ >= 0 && size_t(pg_selected_preview_) < previews.size())
            {
                const auto &item = previews[size_t(pg_selected_preview_)];
                ImGui::TextWrapped("%s", item.pass.c_str());
                for (const auto &route : engine_.render().passRoutes())
                {
                    if (route.node != item.node) continue;
                    supportLabel(route.feature.support);
                    ImGui::SameLine();
                    ImGui::Text("%s  |  %s", diagnosis(engine_.device()->info(), route.feature), route.feature.path);
                    if (*route.reason()) ImGui::TextWrapped("%s", route.reason());
                }
                ImGui::TextDisabled("%s  %u x %u", item.attachment.c_str(), item.width, item.height);
                displayPreview(item, ImGui::GetContentRegionAvail().x);
            }
            else if (pg_output_node_) ImGui::TextDisabled("No attachment produced by this output this frame.");
            ImGui::EndChild();
            return;
        }

        if (!pg_before_edit_ && (ImGui::IsMouseClicked(0) || ImGui::IsMouseClicked(1) || ImGui::IsAnyItemActive()))
            pg_before_edit_ = pg;
        if (ImGui::Button("Preset")) ImGui::OpenPopup("##preset");
        if (ImGui::BeginPopup("##preset"))
        {
            for (uint32_t i = 0; i < (uint32_t)Render::PipelinePreset::Count; ++i)
            {
                const auto preset = (Render::PipelinePreset)i;
                if (ImGui::MenuItem(Render::PipelineGraph::presetName(preset)))
                {
                    pg.loadPreset(preset);
                    pg_error_.clear();
                    pg.compile(&pg_error_);
                }
            }
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Graph file")) ImGui::OpenPopup("##graph_file");
        if (ImGui::BeginPopup("##graph_file"))
        {
            ImGui::InputText(".graph.json", pg_asset_path_, sizeof(pg_asset_path_));
            const auto file = (std::filesystem::path(asset_root_) / pg_asset_path_).string();
            if (ImGui::Button("Load"))
            {
                PipelineGraph loaded;
                pg_error_.clear();
                try
                {
                    if (loaded.loadFromFile(file, &pg_error_)) { pg = std::move(loaded); ImGui::CloseCurrentPopup(); }
                }
                catch (const std::exception &e) { pg_error_ = e.what(); }
            }
            ImGui::SameLine();
            if (ImGui::Button("Save"))
            {
                pg_error_.clear();
                if (pg.saveToFile(file, &pg_error_)) ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("+ Pass"))
            ImGui::OpenPopup("##pg_add_node");

        if (ImGui::BeginPopup("##pg_add_node"))
        {
            for (uint32_t k = 0; k < (uint32_t)Render::GraphNodeKind::Count; ++k)
            {
                const auto kind = (Render::GraphNodeKind)k;
                const auto &spec = Render::PipelineGraph::nodeSpec(kind);
                if (ImGui::MenuItem(spec.display_name))
                {
                    pg.addNode(kind, Math::Vec2(220.0f - pg_pan_.x, 160.0f - pg_pan_.y));
                    pg_error_.clear();
                    pg.compile(&pg_error_);
                }
            }
            ImGui::EndPopup();
        }

        std::string compile_err;
        if (pg.isDirty() && !pg.compile(&compile_err)) pg_error_ = compile_err;
        if (auto *selected = pg.findNode(pg_selected_node_))
        {
            ImGui::TextUnformatted(selected->title.c_str());
            ImGui::SameLine();
            if (ImGui::Checkbox("Enabled", &selected->enabled)) pg.markDirty();
            ImGui::SameLine();
            if (ImGui::SmallButton(pg.soloNode() == selected->id ? "Exit solo" : "Solo"))
                pg.setSoloNode(pg.soloNode() == selected->id ? 0 : selected->id);
            ImGui::SameLine();
            if (ImGui::SmallButton("Show outputs"))
            {
                pg_show_passes_ = true;
                pg_output_node_ = selected->id;
                pg_output_depth_ = false;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Remove node")) { pg.removeNode(selected->id); pg_selected_node_ = 0; }
            else
            {
                if (selected->kind == GraphNodeKind::ScenePass)
                {
                    ImGui::SetNextItemWidth(160);
                    if (ImGui::Combo("Shading", &selected->mode, "Cook-Torrance PBR\0Blinn-Phong\0Unlit\0")) pg.markDirty();
                }
                else if (selected->kind == GraphNodeKind::DirectionalShadow)
                {
                    int c_mode = std::clamp(selected->mode, 0, 4);
                    ImGui::SetNextItemWidth(160);
                    if (ImGui::Combo("Cascades", &c_mode, "Use Global Setting\0 1 Cascade\0 2 Cascades\0 3 Cascades\0 4 Cascades\0"))
                    {
                        selected->mode = c_mode;
                        pg.markDirty();
                    }
                }
                else if (selected->kind == GraphNodeKind::PostProcess)
                {
                    ImGui::SetNextItemWidth(160);
                    if (ImGui::BeginCombo("Effect", postEffectName(PostEffect(selected->mode))))
                    {
                        for (int i = 0; i < int(PostEffect::Count); ++i)
                            if (ImGui::Selectable(postEffectName(PostEffect(i)), selected->mode == i))
                            { selected->mode = i; pg.markDirty(); }
                        ImGui::EndCombo();
                    }
                }
                else if (selected->kind == GraphNodeKind::CameraCommands)
                {
                    if (ImGui::Combo("Event", &selected->mode, "Before scene\0After opaque\0After transparent\0Before post\0After post\0Overlay\0")) pg.markDirty();
                }
                else if (selected->kind == GraphNodeKind::HybridTrace)
                {
                    bool shadows = selected->params.x > 0, denoise = selected->params.w > 0;
                    if (ImGui::Checkbox("Shadows", &shadows)) { selected->params.x = shadows; pg.markDirty(); }
                    ImGui::SameLine();
                    if (ImGui::Checkbox("Denoise", &denoise)) { selected->params.w = denoise; pg.markDirty(); }
                    ImGui::SameLine();
                    if (ImGui::CheckboxFlags("Diffuse GI", &selected->mode, HybridDiffuseGI)) pg.markDirty();
                    ImGui::SameLine();
                    if (ImGui::CheckboxFlags("Compare raster", &selected->mode, HybridCompareRaster)) pg.markDirty();
                    if (ImGui::CheckboxFlags("GPU Ray Queue", &selected->mode, HybridRayQueue)) pg.markDirty();
                    if (selected->mode & HybridRayQueue)
                    {
                        ImGui::SameLine();
                        if (ImGui::CheckboxFlags("Show tiles", &selected->mode, HybridShowTiles)) pg.markDirty();
                        const auto &frame = engine_.render().stats();
                        ImGui::TextDisabled("Frame: %u indirect traces / %u tiles capacity",
                                            frame.ray_queues, frame.ray_tile_capacity);
                        ImGui::TextDisabled("Orange = traced 8x8 tiles. Blue = bypass. Requires compute.");
                    }
                    ImGui::SetNextItemWidth(105);
                    if (ImGui::DragFloat("AO radius", &selected->params.y, 0.01f, 0.f, 100.f)) pg.markDirty();
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(105);
                    if (ImGui::SliderFloat("Reflection strength", &selected->params.z, 0.f, 1.f)) pg.markDirty();
                }
                else if (selected->kind == GraphNodeKind::HdrComposite)
                {
                    if (ImGui::Combo("Tonemap", &selected->mode, "None\0Reinhard\0ACES\0")) pg.markDirty();
                }
                else if (selected->kind == GraphNodeKind::TwoWayBlend)
                {
                    if (ImGui::Combo("Blend", &selected->mode, "Wipe\0Crossfade\0Add\0Multiply\0")) pg.markDirty();
                }
                else if (selected->kind == GraphNodeKind::StylizedFX)
                {
                    if (ImGui::Combo("Style", &selected->mode, "Pixelate\0Posterize\0Scanline\0")) pg.markDirty();
                }
                else if (selected->kind == GraphNodeKind::ColorGrade)
                {
                    if (ImGui::Combo("Grade", &selected->mode, "Tint\0Sepia\0Grayscale\0Invert\0")) pg.markDirty();
                }
                if (selected->kind == GraphNodeKind::ScenePass)
                {
                    for (const auto &layer : {std::pair{"Opaque", SceneOpaque}, {"Transparent", SceneTransparent},
                         {"Particles", SceneParticles}, {"World text", SceneWorldText}, {"Debug", SceneDebug}})
                    {
                        if (ImGui::CheckboxFlags(layer.first, &selected->scene_layers, uint32_t(layer.second))) pg.markDirty();
                        ImGui::SameLine();
                    }
                    ImGui::NewLine();
                }
                if (selected->kind == GraphNodeKind::GaussianSplats && engine_.hasAssets() &&
                    ImGui::BeginCombo("Point cloud", selected->asset.empty() ? "Select PLY" : std::filesystem::path(selected->asset).filename().string().c_str()))
                {
                    for (const auto &asset : engine_.assets().listAssets())
                        if (asset.import_type == Assets::ImportResourceType::GaussianSplat &&
                            ImGui::Selectable(asset.source_path.c_str(), asset.source_path == selected->asset))
                        { selected->asset = asset.source_path; pg.markDirty(); }
                    ImGui::EndCombo();
                }
                if (auto labels = parameterLabels(selected->kind))
                {
                    float *paramValues[] = {&selected->params.x, &selected->params.y, &selected->params.z, &selected->params.w};
                    for (int i = 0; i < 4 && labels[i]; ++i)
                    {
                        ImGui::SetNextItemWidth(82);
                        if (ImGui::DragFloat(labels[i], paramValues[i], 0.01f)) pg.markDirty();
                        if (i == 0 || i == 2) ImGui::SameLine();
                    }
                    ImGui::NewLine();
                }
                if (selected->kind == GraphNodeKind::PostProcess || selected->kind == GraphNodeKind::ColorGrade ||
                    selected->kind == GraphNodeKind::SobelEdge || selected->kind == GraphNodeKind::GaussianSplats)
                    if (ImGui::ColorEdit4("Tint", &selected->tint.r)) pg.markDirty();
            }
        }
        if (!pg_error_.empty()) ImGui::TextWrapped("%s", pg_error_.c_str());
        ImGui::SameLine(0.0f, 16.0f);
        ImGui::TextDisabled("Live Passes: %u  |  Culled: %u", pg.liveNodeCount(), pg.culledNodeCount());

        const ImVec2 canvas_pos = ImGui::GetCursorScreenPos();
        const ImVec2 canvas_sz(std::max(64.0f, avail_size.x - 4.0f),
                               std::max(64.0f, ImGui::GetContentRegionAvail().y - 4.0f));
        ImGui::InvisibleButton("##pg_canvas", canvas_sz,
                               ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
        const bool hovered = ImGui::IsItemHovered();
        ImGuiIO &io = ImGui::GetIO();
        if (hovered && (ImGui::IsMouseDragging(ImGuiMouseButton_Middle) || ImGui::IsMouseDragging(ImGuiMouseButton_Right)))
        {
            pg_pan_.x += io.MouseDelta.x;
            pg_pan_.y += io.MouseDelta.y;
        }

        ImDrawList *dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(canvas_pos, ImVec2(canvas_pos.x + canvas_sz.x, canvas_pos.y + canvas_sz.y), Theme::kBgViewport);
        dl->PushClipRect(canvas_pos, ImVec2(canvas_pos.x + canvas_sz.x, canvas_pos.y + canvas_sz.y), true);

        for (float gx = std::fmod(pg_pan_.x, 32.0f); gx < canvas_sz.x; gx += 32.0f)
            dl->AddLine(ImVec2(canvas_pos.x + gx, canvas_pos.y), ImVec2(canvas_pos.x + gx, canvas_pos.y + canvas_sz.y), IM_COL32(255, 255, 255, 13));
        for (float gy = std::fmod(pg_pan_.y, 32.0f); gy < canvas_sz.y; gy += 32.0f)
            dl->AddLine(ImVec2(canvas_pos.x, canvas_pos.y + gy), ImVec2(canvas_pos.x + canvas_sz.x, canvas_pos.y + gy), IM_COL32(255, 255, 255, 13));

        const float node_w = 175.0f;
        auto pinPos = [&](const Render::GraphNode &n, bool output, size_t slot) -> ImVec2 {
            return ImVec2(canvas_pos.x + pg_pan_.x + n.pos.x + (output ? node_w : 0.0f),
                          canvas_pos.y + pg_pan_.y + n.pos.y + 38.0f + (float)slot * 20.0f);
        };

        // Draw Bezier links
        for (const auto &lnk : pg.links())
        {
            const auto *fn = pg.findNode(lnk.from_node);
            const auto *tn = pg.findNode(lnk.to_node);
            if (!fn || !tn) continue;
            const ImVec2 p0 = pinPos(*fn, true, lnk.from_slot);
            const ImVec2 p1 = pinPos(*tn, false, lnk.to_slot);
            dl->AddBezierCubic(p0, ImVec2(p0.x + 60.0f, p0.y), ImVec2(p1.x - 60.0f, p1.y), p1,
                               Theme::kAccentBright, 2.4f);
        }

        // Draw & drag nodes
        for (auto &node : pg.nodes())
        {
            const auto &spec = Render::PipelineGraph::nodeSpec(node.kind);
            const size_t pin_rows = std::max(spec.inputs.size(), spec.outputs.size());
            const PassPreview *thumbnail = nullptr;
            if (pg_thumbnails_ && node.live)
                for (const auto &item : previews)
                    if (item.node == node.id && !item.depth && item.thumbnail) thumbnail = &item;
            const float thumb_h = thumbnail ? 62.f : 0.f;
            const float node_h = thumb_h + 34.0f + (float)std::max<size_t>(1, pin_rows) * 20.0f + 8.0f;
            const ImVec2 n0(canvas_pos.x + pg_pan_.x + node.pos.x, canvas_pos.y + pg_pan_.y + node.pos.y);
            const ImVec2 n1(n0.x + node_w, n0.y + node_h);

            const ImU32 hdr_col = ImGui::ColorConvertFloat4ToU32(
                ImVec4(spec.header_color.r, spec.header_color.g, spec.header_color.b, node.live ? 0.92f : 0.42f));
            dl->AddRectFilled(n0, n1, node.live ? IM_COL32(36, 42, 52, 240) : IM_COL32(28, 31, 36, 190), 5.0f);
            dl->AddRectFilled(n0, ImVec2(n1.x, n0.y + 24.0f), hdr_col, 5.0f, ImDrawFlags_RoundCornersTop);
            dl->AddRect(n0, n1, node.live ? Theme::kBorder : Theme::kBorderSubtle, 5.0f);
            dl->AddText(ImVec2(n0.x + 8.0f, n0.y + 4.0f), Theme::kTextBright,
                        node.title.empty() ? spec.display_name : node.title.c_str());

            if (thumbnail)
            {
                const float w = std::min(node_w - 8, thumb_h * thumbnail->width / std::max(1u, thumbnail->height));
                dl->AddImage((ImTextureID)thumbnail->thumbnail->color(),
                             ImVec2(n0.x + 4, n1.y - thumb_h - 2), ImVec2(n0.x + 4 + w, n1.y - 2),
                             ImVec2(0, 1), ImVec2(1, 0));
            }
            for (size_t i = 0; i < spec.inputs.size(); ++i)
            {
                const ImVec2 pp = pinPos(node, false, i);
                dl->AddCircleFilled(pp, 4.8f, Theme::kNode2D, 10);
                dl->AddText(ImVec2(pp.x + 8.0f, pp.y - 7.0f), Theme::kTextDim, spec.inputs[i].name);
                if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right) &&
                    std::hypot(io.MousePos.x - pp.x, io.MousePos.y - pp.y) <= 10.0f)
                    pg.disconnectInput(node.id, uint32_t(i));
                if (hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Left) &&
                    pg_link_from_node_ >= 0 && std::hypot(io.MousePos.x - pp.x, io.MousePos.y - pp.y) <= 10.0f)
                {
                    pg_error_.clear();
                    if (pg.addLink((uint32_t)pg_link_from_node_, (uint32_t)pg_link_from_slot_, node.id, (uint32_t)i, &pg_error_))
                        pg.compile(&pg_error_);
                    pg_link_from_node_ = -1;
                }
            }
            for (size_t i = 0; i < spec.outputs.size(); ++i)
            {
                const ImVec2 pp = pinPos(node, true, i);
                dl->AddCircleFilled(pp, 4.8f, Theme::kNodeVfx, 10);
                const ImVec2 ts = ImGui::CalcTextSize(spec.outputs[i].name);
                dl->AddText(ImVec2(pp.x - ts.x - 8.0f, pp.y - 7.0f), Theme::kTextDim, spec.outputs[i].name);
                if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right) &&
                    std::hypot(io.MousePos.x - pp.x, io.MousePos.y - pp.y) <= 10.0f)
                {
                    pg_selected_node_ = node.id;
                    pg_output_node_ = node.id;
                    pg_output_depth_ = spec.outputs[i].type == GraphPinType::DepthBuffer;
                    pg_show_passes_ = true;
                }
                if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
                    std::hypot(io.MousePos.x - pp.x, io.MousePos.y - pp.y) <= 10.0f)
                {
                    pg_link_from_node_ = (int)node.id;
                    pg_link_from_slot_ = (int)i;
                }
            }

            if (hovered && pg_link_from_node_ < 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
                io.MousePos.x >= n0.x && io.MousePos.x <= n1.x && io.MousePos.y >= n0.y && io.MousePos.y <= n0.y + 24.0f)
            {
                pg_selected_node_ = node.id;
                pg_drag_node_id_ = (int)node.id;
            }
            if (pg_drag_node_id_ == (int)node.id)
            {
                if (ImGui::IsMouseDown(ImGuiMouseButton_Left))
                {
                    node.pos.x += io.MouseDelta.x;
                    node.pos.y += io.MouseDelta.y;
                }
                else pg_drag_node_id_ = -1;
            }
        }

        if (pg_link_from_node_ >= 0)
        {
            if (const auto *fn = pg.findNode((uint32_t)pg_link_from_node_))
            {
                const ImVec2 p0 = pinPos(*fn, true, (size_t)pg_link_from_slot_);
                dl->AddBezierCubic(p0, ImVec2(p0.x + 50.0f, p0.y), ImVec2(io.MousePos.x - 50.0f, io.MousePos.y),
                                   io.MousePos, Theme::kGizmoActive, 2.2f);
            }
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) pg_link_from_node_ = -1;
        }

        if (pg_before_edit_ && !ImGui::IsMouseDown(0) && !ImGui::IsMouseDown(1) && !ImGui::IsAnyItemActive())
        {
            if (pg_before_edit_->saveToJson() != pg.saveToJson())
                undo_redo_.push("Edit render pipeline",
                    [this, before = *pg_before_edit_] { engine_.render().pipelineGraph() = before; },
                    [this, after = pg] { engine_.render().pipelineGraph() = after; });
            pg_before_edit_.reset();
        }
        dl->PopClipRect();
        dl->AddRect(canvas_pos, ImVec2(canvas_pos.x + canvas_sz.x, canvas_pos.y + canvas_sz.y), Theme::kBorder);
    }

}
