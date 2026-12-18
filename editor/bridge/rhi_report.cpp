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
        auto feature = [&d](const RHI::Feature &f) -> Json {
            return {{"id", f.id}, {"label", f.label}, {"status", RHI::supportName(f.support)},
                    {"path", f.path}, {"reason", f.reason}, {"implementation", RHI::implementationName(f.implementation)},
                    {"cause", RHI::causeName(f.cause)}, {"translation_limited", RHI::translationLimited(d, f)},
                    {"probe", {{"state", RHI::probeName(f.prerequisite.state)},
                                                                  {"evidence", f.prerequisite.evidence}}}};
        };
        auto provider = [](RHI::IRHIRayTracing *rt) -> Json {
            if (!rt) return nullptr;
            const auto &c = rt->capabilities();
            return {{"hardware", c.hardware_ray_tracing}, {"software", c.software_fallback},
                    {"acceleration_structures", c.acceleration_structures}, {"ray_query", c.ray_query},
                    {"inline_ray_query", c.inline_ray_query}, {"trace_rays", c.trace_rays}, {"ray_queue", c.ray_queue},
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
            {"device_flags", {{"compute", d.supports_compute},
                              {"vrs", d.supports_vrs},
                              {"async_compute", d.supports_async_compute},
                              {"dedicated_compute_family", d.dedicated_compute_family},
                              {"geometry_shader", d.supports_geometry_shader},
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
                       {"physics", {{"backend", engine.physics().activeBackend()},
                                    {"bodies", engine.physics().bodyCount()},
                                    {"terrain_colliders", engine.physics().terrainColliderCount()},
                                    {"step_ms", engine.physics().stepTimeMs()}}},
                       {"hybrid_ray_queue", {{"width", frame.hybrid_width}, {"height", frame.hybrid_height},
                                             {"dispatches", frame.ray_queues}, {"capacity", frame.ray_tile_capacity},
                                             {"overlay", frame.ray_tile_overlay}}},
                       {"virtual_textures", {{"textures", frame.streaming.textures},
                                            {"resident", frame.streaming.resident},
                                            {"capacity", frame.streaming.capacity},
                                            {"wanted", frame.streaming.wanted},
                                            {"pending", frame.streaming.pending},
                                            {"uploaded", frame.streaming.uploaded},
                                            {"upload_bytes", frame.streaming.upload_bytes},
                                            {"mip", frame.streaming.mip},
                                            {"evicted", frame.streaming.evicted},
                                            {"failed", frame.streaming.failed}}},
                       {"atmosphere", {{"active",frame.atmosphere.active}, {"probes",frame.atmosphere.probes},
                                        {"updates",frame.atmosphere.updated}, {"rays",frame.atmosphere.rays},
                                        {"hits",frame.atmosphere.hits}, {"shadow_rays",frame.atmosphere.shadow_rays},
                                        {"instances",frame.atmosphere.instances}, {"blas_builds",frame.atmosphere.builds},
                                        {"skipped",frame.atmosphere.skipped}, {"probe_cpu_ms",frame.atmosphere.cpu_ms}}},
                       {"terrain", {{"tiles", frame.terrain_tiles}, {"uploads", frame.terrain_uploads},
                                    {"trees", frame.vegetation_instances}, {"far_trees", frame.vegetation_far}}},
                       {"animation", {{"gpu_meshes", frame.skin_gpu}, {"cpu_meshes", frame.skin_cpu},
                                      {"dispatches", frame.skin_dispatches}, {"ik_solved", frame.ik_solved},
                                      {"lod_characters", frame.lod_characters}}},
                       {"vrs", {{"requested", frame.vrs_requested}, {"active", frame.vrs.active},
                                {"path", frame.vrs.path}, {"physical_width", frame.vrs.physical_width},
                                {"physical_height", frame.vrs.physical_height}}},
                       {"resolution", {{"source", frame.resolution_source}, {"gpu_ms", frame.resolution_ms},
                                       {"scale", frame.render_scale}, {"scene_width", frame.scene_width},
                                       {"scene_height", frame.scene_height}, {"output_width", frame.output_width},
                                       {"output_height", frame.output_height}}},
                       {"cull_queue", {{"path", frame.cull_queue.path}, {"reason", frame.cull_queue.reason},
                                       {"dispatches", frame.cull_queue.dispatches},
                                       {"async_dispatches", frame.cull_queue.async_dispatches},
                                       {"submissions", frame.cull_queue.submissions},
                                       {"cpu_views", frame.cull_queue.cpu_views}}},
                       {"preview_count", rs.passPreviews().size()}}}
        };
        if (d.backend == RHI::BackendType::Vulkan)
        {
            const auto &vk = d.vulkan;
            doc["vulkan_runtime"] = {
                {"loader_api", vk.loader_api}, {"requested_api", vk.requested_api},
                {"device_api", d.api_version}, {"effective_api", vk.effective_api},
                {"driver_name", vk.driver_name}, {"driver_info", vk.driver_info},
                {"driver_version_raw", vk.driver_version_raw}, {"driver_path", vk.driver_path},
                {"moltenvk", vk.moltenvk}
            };
            const auto &p = d.probes;
            const auto mode = p.vulkan_enabled;
            doc["vulkan_rt"] = {
                {"query_only_requested", p.vulkan_query_only},
                {"dependencies", {{"state", RHI::probeName(p.rt_dependencies.state)},
                                  {"evidence", p.rt_dependencies.evidence}}},
                {"enabled", {{"inline_query", mode.query}, {"trace_rays", mode.pipeline}, {"ray_queue", mode.indirect}}},
                {"init_failed", {{"inline_query", p.query_init_failed}, {"trace_rays", p.pipeline_init_failed},
                                 {"ray_queue", p.indirect_init_failed}}}
            };
        }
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
