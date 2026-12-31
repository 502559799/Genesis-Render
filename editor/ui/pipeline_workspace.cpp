#include "editor/ui/editor_app.hpp"
#include "editor/bridge/rhi_report.hpp"
#include "editor/ui/editor_theme.hpp"
#include "assets/asset_pipeline.hpp"
#include "genesis_shaders_generated.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string_view>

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

        void drawCameraFilter(Render::PipelineGraph &graph, Render::GraphNode &node, Engine &engine)
        {
            using K = Render::GraphNodeKind;
            ImGui::TextWrapped("%s", graph.nodeSpec(node.kind).tooltip);
            auto control = [&](const char *label, float &value, float speed, float min, float max)
            {
                ImGui::SetNextItemWidth(86.f);
                if (ImGui::DragFloat(label, &value, speed, min, max, "%.3f", ImGuiSliderFlags_AlwaysClamp))
                    graph.markDirty();
            };
            auto &p = node.params;
            if (node.kind == K::ScreenReflection)
            {
                ImGui::SetNextItemWidth(115.f);
                if (ImGui::Combo("Max steps", &node.mode, "32\0" "64\0" "96\0")) graph.markDirty();
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("More steps keep thin reflections continuous at higher GPU cost.");
                ImGui::SameLine();
                control("Strength", p.x, .005f, 0.f, 1.f);
                ImGui::SameLine();
                control("Floor Y", p.y, .005f, -10000.f, 10000.f);
                ImGui::SameLine();
                control("Ray length", p.z, .05f, .01f, 500.f);
                ImGui::SameLine();
                control("Hit thickness", p.w, .001f, .001f, 2.f);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Depth tolerance in scene units. Too high can reflect unrelated foreground objects.");
            }
            else if (node.kind == K::DepthOfField)
            {
                control("Focus distance", p.x, .02f, .001f, 10000.f);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Distance along the camera's forward axis, in scene units.");
                ImGui::SameLine();
                control("Sharp width", p.y, .01f, 0.f, 10000.f);
                ImGui::SameLine();
                control("Aperture", p.z, .1f, 0.f, 80.f);
                ImGui::SameLine();
                control("Max px at 1080p", p.w, .05f, 0.f, 16.f);
            }
            else if (node.kind == K::FXAA)
            {
                control("Strength", p.x, .005f, 0.f, 1.f);
                ImGui::SameLine();
                control("Relative threshold", p.y, .001f, 0.f, 1.f);
                ImGui::SameLine();
                control("Min contrast", p.z, .001f, 0.f, 1.f);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Raise the threshold to leave more low-contrast detail intact.");
            }
            else if (node.kind == K::ColorLut)
            {
                ImGui::SetNextItemWidth(200.f);
                const auto label = node.asset.empty() ? "None" : std::filesystem::path(node.asset).filename().string();
                if (ImGui::BeginCombo("LUT strip", label.c_str()))
                {
                    if (ImGui::Selectable("None", node.asset.empty())) { node.asset.clear(); graph.markDirty(); }
                    if (engine.hasAssets())
                        for (const auto &asset : engine.assets().listAssets())
                        {
                            if (asset.import_type != Assets::ImportResourceType::Texture2D &&
                                asset.import_type != Assets::ImportResourceType::Image) continue;
                            if (ImGui::Selectable(asset.virtual_path.c_str(), asset.source_path == node.asset))
                            { node.asset = asset.source_path; graph.markDirty(); }
                        }
                    ImGui::EndCombo();
                }
                ImGui::SameLine();
                ImGui::SetNextItemWidth(110.f);
                if (ImGui::Combo("LUT space", &node.mode, "Linear\0sRGB\0")) graph.markDirty();
                ImGui::SameLine();
                control("Strength", p.x, .005f, 0.f, 1.f);
            }
            if (node.live && node.bypass_reason)
                ImGui::TextColored({1.f,.7f,.4f,1.f}, "Bypassed. %s", node.bypass_reason);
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

    void EditorApp::drawPipelineSettings()
    {
        using namespace Render;
        auto &rsettings = engine_.render().settings();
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
        if (ImGui::CollapsingHeader("Transparent Overdraw & Optimization", ImGuiTreeNodeFlags_DefaultOpen))
        {
            const auto &od = engine_.render().stats().overdraw;
            bool od_changed = false;
            if (ImGui::Checkbox("Overdraw Heatmap", &rsettings.transparent_overdraw_view))
                od_changed = true;
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Pixel-exact GPU heatmap of effective transparent shading cost over dimmed opaque geometry.");
            ImGui::SameLine();
            int res_idx = int(rsettings.transparent_particle_resolution);
            ImGui::SetNextItemWidth(118.f);
            if (ImGui::Combo("Particle Res", &res_idx, "Full (1x)\0Half (1/2x)\0Auto\0"))
            {
                rsettings.transparent_particle_resolution = Render::TransparentResolution(std::clamp(res_idx, 0, 2));
                od_changed = true;
            }
            if (rsettings.transparent_particle_resolution == Render::TransparentResolution::Auto)
            {
                ImGui::SameLine();
                ImGui::SetNextItemWidth(86.f);
                if (ImGui::SliderFloat("Auto Fill", &rsettings.transparent_auto_half_res_fill, 0.25f, 16.0f, "%.2fx"))
                    od_changed = true;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Mobile Preset"))
            {
                rsettings.transparent_particle_resolution = Render::TransparentResolution::Auto;
                rsettings.transparent_auto_half_res_fill = 1.2f;
                rsettings.transparent_tight_billboards = true;
                rsettings.transparent_alpha_discard = true;
                rsettings.transparent_transmittance_cull = true;
                rsettings.transparent_max_particle_screen_size = 0.45f;
                od_changed = true;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Reset##od"))
            {
                const Render::RenderSettings def{};
                rsettings.transparent_overdraw_view = def.transparent_overdraw_view;
                rsettings.transparent_batch_coalescing = def.transparent_batch_coalescing;
                rsettings.transparent_tight_billboards = def.transparent_tight_billboards;
                rsettings.transparent_alpha_discard = def.transparent_alpha_discard;
                rsettings.transparent_particle_resolution = def.transparent_particle_resolution;
                rsettings.transparent_auto_half_res_fill = def.transparent_auto_half_res_fill;
                rsettings.transparent_transmittance_cull = def.transparent_transmittance_cull;
                rsettings.transparent_max_particle_screen_size = def.transparent_max_particle_screen_size;
                rsettings.transparent_overdraw_budget = def.transparent_overdraw_budget;
                od_changed = true;
            }

            if (ImGui::Checkbox("Batch Coalescing", &rsettings.transparent_batch_coalescing)) od_changed = true;
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Merge screen-disjoint and additive transparent batches without changing overlapping draw order.");
            ImGui::SameLine();
            if (ImGui::Checkbox("Tight Billboards", &rsettings.transparent_tight_billboards)) od_changed = true;
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Crop and octagon-chamfer transparent particle corners from texture alpha bounds.");
            ImGui::SameLine();
            if (ImGui::Checkbox("Alpha Discard", &rsettings.transparent_alpha_discard)) od_changed = true;
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Skip blend writes for near-zero alpha texels and depth-occluded soft particles.");
            ImGui::SameLine();
            if (ImGui::Checkbox("Transmittance Cull", &rsettings.transparent_transmittance_cull)) od_changed = true;
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Skip CPU billboard particles hidden behind opaque-accumulated front alpha clouds.");

            ImGui::SetNextItemWidth(110.f);
            if (ImGui::SliderFloat("Max Screen H", &rsettings.transparent_max_particle_screen_size, 0.0f, 1.0f,
                                   rsettings.transparent_max_particle_screen_size <= 0.0f ? "Off" : "%.2f"))
                od_changed = true;
            ImGui::SameLine();
            int bud = int(rsettings.transparent_overdraw_budget);
            ImGui::SetNextItemWidth(100.f);
            if (ImGui::SliderInt("Layer Budget", &bud, 0, 32, bud == 0 ? "Off" : "%d"))
            {
                rsettings.transparent_overdraw_budget = uint32_t(std::clamp(bud, 0, 64));
                od_changed = true;
            }

            const float saved = od.raw_fill_ratio > 1e-4f
                ? std::clamp((1.0f - od.effective_fill_ratio / od.raw_fill_ratio) * 100.0f, 0.0f, 100.0f) : 0.0f;
            ImGui::TextDisabled("Fill: %.2fx -> %.2fx (saved %.0f%%)  Peak:%u  Hot(>4x):%.1f%%  Draws:%u  DepthSplits:%u  AddMerged:%u",
                                od.raw_fill_ratio, od.effective_fill_ratio, saved,
                                od.max_layers, od.hot_tiles_pct, od.transparent_draws,
                                od.depth_pass_splits, od.additive_merged);
            ImGui::TextDisabled("Half-Res:%s (%u parts, %u pass)  Tight:%u  Culled: occ %u / bud %u / near %u / sub %u / frus %u",
                                od.half_res_active ? "ON" : "OFF", od.half_res_particles, od.half_res_passes,
                                od.tight_cutout_particles, od.culled_occluded, od.culled_budget,
                                od.culled_near_size, od.culled_subpixel, od.culled_frustum);
            if (od_changed) undo_redo_.markExplicitDirty();
        }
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
        ImGui::SetNextItemOpen(rsettings.effect_tier != EffectTier::Inherit, ImGuiCond_Once);
        if (ImGui::CollapsingHeader("Effect quality"))
        {
            auto &render = engine_.render();
            const auto &d = render.qualityDevice();
            const auto &frame = render.stats();
            int choice = int(rsettings.effect_tier);
            ImGui::SetNextItemWidth(185.f);
            if (ImGui::Combo("Scene tier", &choice, "Inherit Player\0Scene (original)\0Auto on device\0Low\0Medium\0High\0"))
            {
                rsettings.effect_tier = EffectTier(choice);
                undo_redo_.markExplicitDirty();
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip(
                "Saved with the scene. Inherit lets the exported Player choose. Scene preserves the original costs.\n"
                "Mobile Auto also checks GPU load during scene startup. Mobile Low reduces shading samples.\n"
                "Fixed tiers cap enabled effects and leave resolution and HUD alone.");
            const auto q = render.effectQuality();
            if (avail_size.x > 480.f) ImGui::SameLine();
            ImGui::Text("  Active tier   %s", tierName(q.effective));
            if (q.requested == EffectTier::Auto)
            {
                if (d.ram_mib) ImGui::Text("System RAM   %u MiB", d.ram_mib);
                else ImGui::TextUnformatted("System RAM   unknown");
                ImGui::SameLine();
                ImGui::TextWrapped("   Max texture edge   %u px    Compute   %s", d.max_texture, d.compute ? "yes" : "no");
                const std::string_view reason = q.reason;
                ImGui::TextWrapped("%s", reason == "low_memory" ? "At most 4 GiB of system RAM." :
                    reason == "sustained_gpu_load" ? "Sustained GPU load reduced the mobile tier for this scene." :
                    reason == "texture_limit" ? "Maximum texture edge is 4096 or less." :
                    reason == "unknown_capacity" ? "Missing device limits. Using the medium fallback." :
                    reason == "moderate_memory" ? "System RAM is below 7.5 GiB." :
                    reason == "moderate_texture_limit" ? "Maximum texture edge is below 16384." :
                    reason == "no_compute" ? "Compute is unavailable on this backend." :
                    "At least 7.5 GiB of RAM, 16384 px texture support and compute.");
                if (ImGui::IsItemHovered()) ImGui::SetTooltip(
                    "A capacity estimate for this device. Check frame times in Profiler on the target device.");
            }
            if (ImGui::BeginTable("Effect budgets", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
            {
                ImGui::TableSetupColumn("Effect");
                ImGui::TableSetupColumn("Limit");
                ImGui::TableSetupColumn("Last frame");
                ImGui::TableHeadersRow();
                auto row = [&](const char *label, uint32_t cap, uint32_t actual, const char *help) {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(label);
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", help);
                    ImGui::TableNextColumn();
                    if (q.effective == EffectTier::Scene) ImGui::TextDisabled("Original");
                    else ImGui::Text("%u", cap);
                    ImGui::TableNextColumn();
                    if (actual && frame.quality.requested == q.requested) ImGui::Text("%u", actual);
                    else ImGui::TextDisabled("-");
                };
                const auto &l = q.limits;
                row("Shadow atlas", l.atlas, frame.shadow_atlas, "Directional shadow texture edge in pixels.");
                row("Cascades", l.cascades, frame.shadow_cascades, "Directional shadow splits after graph overrides.");
                row("SSR steps", l.reflection_steps, frame.reflection_steps, "Largest ray step limit sent to a floor reflection pass.");
                row("Volume steps", l.volume_steps, frame.volume_steps, "Cloud sample setting. Fog uses half, with at least four per segment.");
                row("DDGI updates", l.probes_per_frame, frame.atmosphere.updated, "Probes refreshed this frame. Static lighting can finish and stop.");
                ImGui::EndTable();
            }
            ImGui::TextDisabled("A dash means no work was recorded. Resolution is independent.");
        }
        ImGui::SetNextItemOpen(rsettings.prewarm_pipelines && rsettings.effect_tier == EffectTier::Inherit, ImGuiCond_Once);
        if (ImGui::CollapsingHeader("Shader pipelines"))
        {
            auto &render = engine_.render();
            const auto &w = render.pipelineWarmup();
            if (ImGui::Checkbox("Prewarm on scene load", &rsettings.prewarm_pipelines))
                undo_redo_.markExplicitDirty();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip(
                "Save with the scene to prepare up to 32 graphics pipelines during load.\n"
                "Trades loading time for fewer first-frame stalls. Other variants are created on demand.");
            ImGui::SameLine();
            if (ImGui::Button("Warm now")) render.prewarmPipelines(engine_.world(), engine_.config().headless);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip(
                "Prepare current scene variants once. Already drawn variants are cached.\n"
                "The first-frame measurement stays unchanged. Restart to test a cold cache.");
            if (w.requested)
                ImGui::TextWrapped("Last warmup   %u new   %u cached   %u failed   %.2f ms%s",
                    unsigned(w.warm.created), unsigned(w.warm.hits), unsigned(w.warm.failed), w.elapsed_ms,
                    w.limited ? "   32-key limit" : "");
            if (w.first_ready)
                ImGui::TextWrapped("First frame   %u new   %.2f ms     Last frame   %u new   %u hits   %.2f ms",
                    unsigned(w.first.created), w.first.create_ms, unsigned(w.last.created),
                    unsigned(w.last.hits), w.last.create_ms);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip(
                "CPU creation time for the first frame after scene load and the last frame.\n"
                "Includes environment baking and Editor preview pipelines. Excludes GPU execution.");
            if (w.first.failed || w.last.failed)
                ImGui::TextColored(Theme::vec4(Theme::kWarning), "Failed requests   first %u   last %u",
                                    unsigned(w.first.failed), unsigned(w.last.failed));
            size_t bytes = 0, variants = 0;
            for (size_t i = 0; i < Shaders::shaderCount(); ++i)
            {
                const auto *s = Shaders::shaderAt(i);
                bytes += s->glsl_size + s->msl_size + s->wgsl_size + s->spirv_words * sizeof(uint32_t);
                variants += !!s->glsl + !!s->msl + !!s->wgsl + !!s->spirv;
            }
            ImGui::TextDisabled("Build   %zu shaders   %zu variants   %.2f MiB", Shaders::shaderCount(), variants, bytes / 1048576.);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip(
                "Shader payloads embedded for enabled backends. WebGPU uses both WGSL and SPIR-V.\n"
                "This figure excludes driver caches, textures and package assets.");
        }
        const auto &post = engine_.render().stats().post;
        if (path == 2)
        {
            if (ImGui::Checkbox("Fuse output", &rsettings.fuse_output)) undo_redo_.markExplicitDirty();
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Combine the final HDR Composite or linear FXAA with Viewport Output at 1:1.\n"
                                  "Turn off Pass inspector, Thumbnails and Solo to see the runtime path.");
            ImGui::SameLine();
            const std::string_view route = post.output;
            if (route == "fxaa" || route == "composite")
                ImGui::TextColored(Theme::vec4(Theme::kSuccess), "Fused with %s",
                                   route == "fxaa" ? "FXAA" : "HDR Composite");
            else if (route == "preview")
                ImGui::TextWrapped("Separate output while previews are active");
            else if (route == "resample")
                ImGui::TextWrapped("Separate output for resolution scaling");
            else if (route == "solo")
                ImGui::TextWrapped("Separate output for Solo");
            else if (route == "separate")
                ImGui::TextWrapped("Separate output for this final pass");
            else
                ImGui::TextDisabled("Output: %s", post.output);
        }
        ImGui::TextWrapped("Post draws %u    Color writes %.2f MiB/frame    Graph targets %u (%.2f MiB)",
                           post.draws, post.write_bytes / 1048576., post.targets, post.target_bytes / 1048576.);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Estimated full-target color writes for post effects and blits, including half resolution.\n"
                              "Graph targets count AO, Bloom and the graph pool. Excludes camera, history and previews.\n"
                              "These sizes do not measure device memory traffic.");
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
        if (ImGui::CollapsingHeader("Renderer settings   /   Streaming, DDGI, TAA, shadows, GPU Driven, resolution, meshlets"))
        {
            const float h = std::clamp(ImGui::GetContentRegionAvail().y * .4f, 88.f, 280.f);
            if (ImGui::BeginChild("##global_settings", {0, h}, true)) drawPipelineSettings();
            ImGui::EndChild();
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
                    pg_canvas_ = PipelineCanvas{};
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
                    if (loaded.loadFromFile(file, &pg_error_)) { pg = std::move(loaded); pg_canvas_ = PipelineCanvas{}; ImGui::CloseCurrentPopup(); }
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
                    pg_canvas_.selected = pg.addNode(kind, Math::Vec2((220.f - pg_canvas_.pan.x) / pg_canvas_.zoom,
                                                                       (160.f - pg_canvas_.pan.y) / pg_canvas_.zoom));
                    pg_error_.clear();
                    pg.compile(&pg_error_);
                }
            }
            ImGui::EndPopup();
        }

        ImGui::SameLine();
        if (ImGui::Button("Fit")) pg_canvas_.fit = true;
        ImGui::SameLine();
        if (ImGui::SmallButton("Help##pipeline")) ImGui::OpenPopup("Pipeline help");
        if (ImGui::BeginPopup("Pipeline help"))
        {
            ImGui::PushTextWrapPos(410.f);
            ImGui::TextWrapped("Drag a port in either direction. Drag an existing wire to change its source or destination. Right-click a wire or input to disconnect, or an output to inspect. Drop on empty space or press Esc to cancel.");
            ImGui::TextWrapped("Scroll to zoom. Drag empty space to pan. Select a pass to edit its settings.");
            ImGui::TextWrapped("Scene Geometry evaluates surface graphs on the meshes it draws. Its Shading setting applies to Renderer Default materials. Inspect each material under Open Material Graph.");
            ImGui::PopTextWrapPos();
            ImGui::EndPopup();
        }
        std::string compile_err;
        if (pg.isDirty() && !pg.compile(&compile_err)) pg_error_ = compile_err;
        if (auto *selected = pg.findNode(pg_canvas_.selected))
        {
            ImGui::TextUnformatted(selected->title.c_str());
            ImGui::SameLine();
            if (ImGui::Checkbox("Enabled", &selected->enabled)) pg.markDirty();
            if (selected->isCameraFilter() && ImGui::IsItemHovered())
                ImGui::SetTooltip("Disable to pass the original image through without drawing this effect.");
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
            if (ImGui::SmallButton("Remove node")) { pg.removeNode(selected->id); pg_canvas_.selected = 0; }
            else
            {
                if (selected->isCameraFilter()) drawCameraFilter(pg, *selected, engine_);
                else if (selected->kind == GraphNodeKind::ViewportOutput)
                {
                    ImGui::SetNextItemWidth(180.f);
                    if (ImGui::Combo("Display transfer", &selected->mode, "Gamma (legacy)\0sRGB (IEC 61966-2-1)\0")) pg.markDirty();
                    if (selected->mode == 0)
                    {
                        ImGui::SameLine();
                        ImGui::SetNextItemWidth(90.f);
                        if (ImGui::DragFloat("Gamma", &selected->params.x, .01f, .1f, 5.f)) pg.markDirty();
                    }
                    ImGui::TextDisabled("Encoded once for linear color. Display-ready inputs pass through.");
                }
                else if (selected->kind == GraphNodeKind::ScenePass)
                {
                    ImGui::SetNextItemWidth(160);
                    if (ImGui::Combo("Shading", &selected->mode, "Cook-Torrance PBR\0Blinn-Phong\0Unlit\0")) pg.markDirty();
                    ImGui::SameLine();
                    ImGui::TextDisabled("Applies to Renderer Default materials");
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Explicit material shading takes priority. Unlit ignores Roughness and Metallic outputs.");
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
                    ImGui::BeginCombo("Point cloud", selected->asset.empty() ? "Select PLY / SPLAT / SPZ" : std::filesystem::path(selected->asset).filename().string().c_str()))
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
        if (!pg_error_.empty()) ImGui::TextColored({1.f,.63f,.47f,1.f}, "%s", pg_error_.c_str());
        else ImGui::TextDisabled("Live passes %u   /   Culled %u   /   Zoom %.0f%%", pg.liveNodeCount(), pg.culledNodeCount(), pg_canvas_.zoom * 100.f);

        const ImVec2 canvas_sz(std::max(64.0f, avail_size.x - 4.0f),
                               std::max(64.0f, ImGui::GetContentRegionAvail().y - 4.0f));
        if (auto output = pg_canvas_.draw(pg, canvas_sz, previews, pg_thumbnails_, pg_error_))
        {
            pg_output_node_ = output.node;
            const auto &spec = pg.nodeSpec(pg.findNode(output.node)->kind);
            pg_output_depth_ = spec.outputs[output.index()].type == GraphPinType::DepthBuffer;
            pg_show_passes_ = true;
        }
        if (pg_before_edit_ && !ImGui::IsMouseDown(0) && !ImGui::IsMouseDown(1) && !ImGui::IsAnyItemActive())
        {
            if (pg_before_edit_->saveToJson() != pg.saveToJson())
                undo_redo_.push("Edit render pipeline",
                    [this, before = *pg_before_edit_] { engine_.render().pipelineGraph() = before; },
                    [this, after = pg] { engine_.render().pipelineGraph() = after; });
            pg_before_edit_.reset();
        }
    }

}
