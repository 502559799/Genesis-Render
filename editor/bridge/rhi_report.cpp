#include "editor/bridge/rhi_report.hpp"
#include "rhi/rhi_raytracing.hpp"

namespace Genesis::Editor
{
    nlohmann::json rhiReport(Engine &engine, const std::vector<RHI::Feature> &matrix)
    {
        using Json = nlohmann::json;
        auto &device = *engine.device();
        const auto &d = device.info();
        const auto &rs = engine.render();
        const auto &frame = rs.stats();
        auto feature = [](const RHI::Feature &f) -> Json {
            return {{"id", f.id}, {"label", f.label}, {"status", RHI::supportName(f.support)},
                    {"path", f.path}, {"reason", f.reason}, {"implementation", RHI::implementationName(f.implementation)},
                    {"cause", RHI::causeName(f.cause)}, {"probe", {{"state", RHI::probeName(f.prerequisite.state)},
                                                                  {"evidence", f.prerequisite.evidence}}}};
        };
        auto provider = [](RHI::IRHIRayTracing *rt) -> Json {
            if (!rt) return nullptr;
            const auto &c = rt->capabilities();
            return {{"hardware", c.hardware_ray_tracing}, {"software", c.software_fallback},
                    {"acceleration_structures", c.acceleration_structures}, {"ray_query", c.ray_query},
                    {"inline_ray_query", c.inline_ray_query}, {"trace_rays", c.trace_rays},
                    {"portable_compute_dispatch", c.portable_compute_dispatch}, {"async_build", c.async_build},
                    {"compaction", c.compaction}, {"incremental_update", c.incremental_update},
                    {"max_recursion_depth", c.max_recursion_depth}, {"dedicated_compute_queue", c.dedicated_compute_queue}};
        };
        Json doc = {
            {"schema_version", 2}, {"runtime", "desktop"}, {"backend", RHI::backendTypeName(device.backend())},
            {"device", d.device_name}, {"api", d.api_version}, {"device_lost", device.deviceLost()},
            {"limits", {{"max_texture_size", d.max_texture_size}, {"texture_units", d.max_texture_image_units},
                        {"uniform_bindings", d.max_uniform_buffer_bindings}, {"uniform_bytes", d.max_uniform_buffer_range},
                        {"uniform_alignment", d.min_uniform_buffer_offset_alignment}, {"push_bytes", d.max_push_constant_size}}},
            {"device_flags", {{"compute", d.supports_compute}, {"geometry_shader", d.supports_geometry_shader},
                              {"tessellation", d.supports_tessellation}, {"multisample", d.supports_multisample},
                              {"srgb_framebuffer", d.supports_srgb_framebuffer}}},
            {"depth", RHI::pixelFormatName(d.depth_format)}, {"clip_depth_zero_to_one", d.clip_depth_zero_to_one},
            {"present_row0_top", d.present_row0_top}, {"frames_in_flight", d.frames_in_flight},
            {"primary_rt", provider(device.rayTracing())}, {"portable_rt", provider(device.portableRayTracing())},
            {"rt_init_failed", d.probes.rt_init_failed},
            {"features", Json::array()},
            {"frame", {{"index", frame.frame_index}, {"requested", frame.requested_pipeline},
                       {"effective", frame.effective_pipeline}, {"fallback", frame.pipeline_fallback},
                       {"source_error", rs.pipelineSourceError()}, {"routes", Json::array()},
                       {"preview_count", rs.passPreviews().size()}}}
        };
        for (const auto &f : matrix) doc["features"].push_back(feature(f));
        for (const auto &route : rs.passRoutes())
        {
            auto row = feature(route.feature);
            row["node"] = route.node;
            row["reason"] = route.reason();
            doc["frame"]["routes"].push_back(std::move(row));
        }
        return doc;
    }
}
