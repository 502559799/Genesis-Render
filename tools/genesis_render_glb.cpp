/*
 * Genesis Render - Headless animated GLB studio renderer
 *
 * Renders an animated glTF/GLB (skinned or morph-target, textured or untextured)
 * with Blender-equivalent studio framing, lighting, white world IBL, pure white
 * background, soft directional shadows, Standard sRGB color management, and SSAA.
 */
#include "animation/animation_system.hpp"
#include "animation/skeleton.hpp"
#include "engine/engine.hpp"
#include "foundation_layer/genesis_log.hpp"
#include "resource/resource_types.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <vector>

using namespace Genesis;

namespace
{
    constexpr float kDefaultFps = 24.0f;
    constexpr float kFovDegrees = 40.0f;
    constexpr float kCameraMargin = 1.1f;
    constexpr float kDefaultExposureEv = -1.1f;
    constexpr float kDefaultWorldStrength = 0.65f;

    // Mint clay (sRGB 76, 156, 128), matching render_mesh_blender.py
    constexpr float kClaySrgb[3] = {76.0f / 255.0f, 156.0f / 255.0f, 128.0f / 255.0f};
    constexpr float kClayRoughness = 0.45f;

    struct StudioLight
    {
        // Direction from surface TOWARD light in glTF Y-up (+Z front, +Y up),
        // converted from Blender Z-up (x_b, y_b, z_b) -> (x_b, z_b, -y_b).
        Math::Vec3 toward;
        float energy;
        bool shadow;
    };

    // Matches render_mesh_blender.py LIGHTS:
    //   Light 0: Blender (-0.39, -0.58, 0.72), energy 6.0, shadow False
    //   Light 1: Blender ( 0.00, -0.45, 0.89), energy 3.3, shadow True
    const StudioLight kStudioLights[2] = {
        {Math::Vec3(-0.39f, 0.72f, 0.58f), 6.0f, false},
        {Math::Vec3(0.00f, 0.89f, 0.45f), 3.3f, true},
    };

    float srgbToLinear(float c)
    {
        if (c <= 0.04045f) return c / 12.92f;
        return std::pow((c + 0.055f) / 1.055f, 2.4f);
    }

    float linearToSrgb(float c)
    {
        c = std::clamp(c, 0.0f, 1.0f);
        if (c <= 0.0031308f) return c * 12.92f;
        return 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
    }

    struct Options
    {
        std::string input;
        std::string raw_out;
        std::string png_dir;
        float azimuth = 0.0f;
        float elevation = 10.0f;
        uint32_t size = 512;
        float fps_override = 0.0f;
        uint32_t ssaa = 2;
        bool ssao = false;
        bool shadows = true;
        float exposure_ev = kDefaultExposureEv;
        float world_strength = kDefaultWorldStrength;
        float key_scale = 1.0f;
        float fill_scale = 1.0f;
        float shadow_strength = 0.85f;
        float shadow_pcf = 2.5f;
        uint32_t shadow_map_size = 2048;
#if defined(__APPLE__)
        RHI::BackendType backend = RHI::BackendType::Metal;
#else
        RHI::BackendType backend = RHI::BackendType::Vulkan;
#endif
        bool verbose = false;
    };

    void printUsage(const char *prog)
    {
        std::fprintf(stderr,
                     "Usage: %s --input <animated.glb> [--raw-out <file.rgb>] [--png-dir <dir>]\n"
                     "          [--azimuth deg] [--elevation deg] [--size px] [--fps rate]\n"
                     "          [--ssaa 1|2|4] [--ssao] [--no-shadows]\n"
                     "          [--exposure-ev val] [--world-strength val] [--key-scale val] [--fill-scale val]\n"
                     "          [--shadow-strength val] [--shadow-pcf val] [--shadow-size px]\n"
                     "          [--backend metal|vulkan|gl|webgpu] [--verbose]\n",
                     prog);
    }

    bool parseArgs(int argc, char **argv, Options &opt)
    {
        for (int i = 1; i < argc; ++i)
        {
            std::string a = argv[i];
            auto next = [&]() -> std::string
            {
                return (i + 1 < argc) ? std::string(argv[++i]) : std::string();
            };
            if (a == "-h" || a == "--help") { printUsage(argv[0]); return false; }
            else if (a == "--input") opt.input = next();
            else if (a == "--raw-out") opt.raw_out = next();
            else if (a == "--png-dir") opt.png_dir = next();
            else if (a == "--azimuth") opt.azimuth = std::stof(next());
            else if (a == "--elevation") opt.elevation = std::stof(next());
            else if (a == "--size") opt.size = (uint32_t)std::max(16, std::stoi(next()));
            else if (a == "--fps") opt.fps_override = std::stof(next());
            else if (a == "--ssaa") opt.ssaa = (uint32_t)std::clamp(std::stoi(next()), 1, 4);
            else if (a == "--ssao") opt.ssao = true;
            else if (a == "--no-shadows") opt.shadows = false;
            else if (a == "--exposure-ev") opt.exposure_ev = std::stof(next());
            else if (a == "--world-strength") opt.world_strength = std::stof(next());
            else if (a == "--key-scale") opt.key_scale = std::stof(next());
            else if (a == "--fill-scale") opt.fill_scale = std::stof(next());
            else if (a == "--shadow-strength") opt.shadow_strength = std::stof(next());
            else if (a == "--shadow-pcf") opt.shadow_pcf = std::stof(next());
            else if (a == "--shadow-size") opt.shadow_map_size = (uint32_t)std::max(256, std::stoi(next()));
            else if (a == "--verbose") opt.verbose = true;
            else if (a == "--backend")
            {
                std::string b = next();
                if (b == "gl" || b == "opengl") opt.backend = RHI::BackendType::OpenGL;
                else if (b == "vk" || b == "vulkan") opt.backend = RHI::BackendType::Vulkan;
                else if (b == "metal" || b == "mtl") opt.backend = RHI::BackendType::Metal;
                else if (b == "webgpu" || b == "wgpu") opt.backend = RHI::BackendType::WebGPU;
                else
                {
                    std::fprintf(stderr, "Unknown backend: %s\n", b.c_str());
                    return false;
                }
            }
            else
            {
                std::fprintf(stderr, "Unknown argument: %s\n", a.c_str());
                return false;
            }
        }
        if (opt.input.empty())
        {
            printUsage(argv[0]);
            return false;
        }
        return true;
    }

    void detectAnimationTiming(const ModelData &model, uint32_t &out_frames, float &out_fps)
    {
        out_frames = 1;
        out_fps = kDefaultFps;
        if (model.animations.empty()) return;
        const auto &clip = model.animations.front();
        if (!clip || clip->tracks.empty()) return;
        size_t max_keys = 1;
        float max_time = clip->duration;
        for (const auto &track : clip->tracks)
        {
            if (track.keys.size() > max_keys) max_keys = track.keys.size();
            if (!track.keys.empty()) max_time = std::max(max_time, track.keys.back().time);
        }
        out_frames = (uint32_t)std::max<size_t>(1, max_keys);
        if (out_frames > 1 && max_time > 1e-6f)
            out_fps = (float)(out_frames - 1) / max_time;
    }

    void applyClayFallback(ModelData &model)
    {
        bool any_unmaterialed = false;
        for (const MeshData &md : model.meshes)
            if (!md.has_material) { any_unmaterialed = true; break; }
        if (!any_unmaterialed) return;

        MaterialData clay;
        clay.name = "Clay";
        clay.base_color_factor = Math::Color(
            srgbToLinear(kClaySrgb[0]),
            srgbToLinear(kClaySrgb[1]),
            srgbToLinear(kClaySrgb[2]),
            1.0f);
        clay.roughness_factor = kClayRoughness;
        clay.metallic_factor = 0.0f;
        clay.double_sided = true;

        const int32_t clay_index = (int32_t)model.materials.size();
        model.materials.push_back(clay);
        for (MeshData &md : model.meshes)
            if (!md.has_material) md.material_index = clay_index;
    }

    void evaluateAtTime(ECS::World &world, Animation::AnimationSystem &anim_sys,
                        ECS::Entity entity, const std::string &clip_name, float time_sec)
    {
        if (!clip_name.empty())
        {
            if (Animation::AnimationPlayer *player = anim_sys.player(world, entity))
            {
                if (player->currentClip() != clip_name) player->play(clip_name, time_sec);
                player->seek(time_sec, false);
                player->pause(true);
            }
        }
        world.update(0.0f);
    }

    std::vector<Math::Vec3> collectAnimationPoints(ECS::World &world,
                                                   Animation::AnimationSystem &anim_sys,
                                                   ECS::Entity entity,
                                                   const ModelData &model,
                                                   const std::string &clip_name,
                                                   uint32_t num_frames,
                                                   float duration)
    {
        std::vector<Math::Vec3> points;
        const uint32_t sample_count = std::min<uint32_t>(60u, std::max<uint32_t>(1u, num_frames));
        std::vector<uint32_t> frames;
        frames.reserve(sample_count);
        for (uint32_t i = 0; i < sample_count; ++i)
        {
            uint32_t f = (sample_count == 1 || num_frames <= 1)
                ? 0u
                : (uint32_t)std::lround((double)i * (double)(num_frames - 1) / (double)(sample_count - 1));
            if (frames.empty() || frames.back() != f) frames.push_back(f);
        }

        const auto &placed = model.flattenedNodes();
        for (uint32_t f : frames)
        {
            const float t = (num_frames > 1) ? duration * ((float)f / (float)(num_frames - 1)) : 0.0f;
            evaluateAtTime(world, anim_sys, entity, clip_name, t);
            const auto *skel = world.getComponent<ECS::SkeletonComponent>(entity);
            for (const ModelData::PlacedMesh &pm : placed)
            {
                if (pm.mesh_index < 0 || (size_t)pm.mesh_index >= model.meshes.size()) continue;
                const ECS::SkinnedMeshData *skinned = (skel && skel->initialized)
                    ? skel->findMesh(pm.node_index, pm.mesh_index)
                    : nullptr;
                const std::vector<Vertex> &verts = (skinned && skinned->skinned && !skinned->vertices.empty())
                    ? skinned->vertices
                    : model.meshes[(size_t)pm.mesh_index].vertices;
                const Math::Mat4 xform = (skinned && skinned->skinned && !skinned->vertices.empty())
                    ? Math::Mat4::identity()
                    : ((skel && skel->initialized && pm.node_index >= 0 && (size_t)pm.node_index < skel->global_poses.size())
                           ? skel->global_poses[(size_t)pm.node_index]
                           : pm.transform);
                const size_t stride = std::max<size_t>(1, verts.size() / 20000);
                for (size_t vi = 0; vi < verts.size(); vi += stride)
                    points.push_back(xform.transformPoint(Math::Vec3(verts[vi].position)));
            }
        }
        return points;
    }

    void fitCamera(const std::vector<Math::Vec3> &points,
                   const Math::Vec3 &view,
                   float fov_deg,
                   float margin,
                   Math::Vec3 &out_target,
                   float &out_distance,
                   float &out_radius)
    {
        if (points.empty())
        {
            out_target = Math::Vec3(0.0f);
            out_distance = 3.0f;
            out_radius = 1.0f;
            return;
        }
        Math::Vec3 right = Math::normalize(Math::cross(Math::Vec3(0.0f, 1.0f, 0.0f), view));
        Math::Vec3 up = Math::cross(view, right);

        float min_x = std::numeric_limits<float>::infinity();
        float max_x = -std::numeric_limits<float>::infinity();
        float min_y = min_x, max_y = max_x, min_z = min_x, max_z = max_x;

        for (const Math::Vec3 &p : points)
        {
            const float x = Math::dot(p, right);
            const float y = Math::dot(p, up);
            const float z = Math::dot(p, view);
            min_x = std::min(min_x, x); max_x = std::max(max_x, x);
            min_y = std::min(min_y, y); max_y = std::max(max_y, y);
            min_z = std::min(min_z, z); max_z = std::max(max_z, z);
        }

        const float mid_x = 0.5f * (min_x + max_x);
        const float mid_y = 0.5f * (min_y + max_y);
        const float mid_z = 0.5f * (min_z + max_z);
        out_target = right * mid_x + up * mid_y + view * mid_z;
        out_radius = 0.5f * Math::length(Math::Vec3(max_x - min_x, max_y - min_y, max_z - min_z));

        const float tan_half = std::tan(Math::toRadians(fov_deg) * 0.5f);
        float distance = 0.1f;
        for (const Math::Vec3 &p : points)
        {
            const float x = Math::dot(p, right);
            const float y = Math::dot(p, up);
            const float z = Math::dot(p, view);
            const float lateral = std::max(std::fabs(x - mid_x), std::fabs(y - mid_y));
            distance = std::max(distance, (z - mid_z) + lateral * margin / tan_half);
        }
        out_distance = distance;
    }

    void downsampleLinearRgbaToRgb(const std::vector<uint8_t> &src_rgba,
                                   uint32_t src_w, uint32_t src_h,
                                   uint32_t dst_w, uint32_t dst_h,
                                   uint32_t ssaa,
                                   std::vector<uint8_t> &dst_rgb)
    {
        dst_rgb.resize((size_t)dst_w * dst_h * 3);
        if (ssaa <= 1 || (src_w == dst_w && src_h == dst_h))
        {
            for (size_t i = 0, n = (size_t)dst_w * dst_h; i < n; ++i)
            {
                dst_rgb[i * 3 + 0] = src_rgba[i * 4 + 0];
                dst_rgb[i * 3 + 1] = src_rgba[i * 4 + 1];
                dst_rgb[i * 3 + 2] = src_rgba[i * 4 + 2];
            }
            return;
        }
        static float lut[256];
        static bool lut_init = false;
        if (!lut_init)
        {
            for (int i = 0; i < 256; ++i) lut[i] = srgbToLinear((float)i / 255.0f);
            lut_init = true;
        }
        const float inv = 1.0f / (float)(ssaa * ssaa);
        for (uint32_t y = 0; y < dst_h; ++y)
        {
            for (uint32_t x = 0; x < dst_w; ++x)
            {
                float r = 0.0f, g = 0.0f, b = 0.0f;
                for (uint32_t sy = 0; sy < ssaa; ++sy)
                {
                    const uint32_t py = std::min(src_h - 1, y * ssaa + sy);
                    for (uint32_t sx = 0; sx < ssaa; ++sx)
                    {
                        const uint32_t px = std::min(src_w - 1, x * ssaa + sx);
                        const size_t idx = ((size_t)py * src_w + px) * 4;
                        r += lut[src_rgba[idx + 0]];
                        g += lut[src_rgba[idx + 1]];
                        b += lut[src_rgba[idx + 2]];
                    }
                }
                const size_t out_idx = ((size_t)y * dst_w + x) * 3;
                dst_rgb[out_idx + 0] = (uint8_t)std::lround(linearToSrgb(r * inv) * 255.0f);
                dst_rgb[out_idx + 1] = (uint8_t)std::lround(linearToSrgb(g * inv) * 255.0f);
                dst_rgb[out_idx + 2] = (uint8_t)std::lround(linearToSrgb(b * inv) * 255.0f);
            }
        }
    }
} // namespace

int main(int argc, char **argv)
{
    Options opt;
    if (!parseArgs(argc, argv, opt)) return 1;

    if (!opt.verbose)
        Genesis::Logger::instance().setMinLevel(Genesis::LogLevel::Error);

    const uint32_t render_size = opt.size * opt.ssaa;

    Engine engine;
    EngineConfig cfg;
    cfg.app_name = "GenesisRenderGLB";
    cfg.width = render_size;
    cfg.height = render_size;
    cfg.backend = opt.backend;
    cfg.headless = true;
    cfg.vsync = false;
    cfg.enable_ui = false;
    cfg.enable_audio = false;
    cfg.enable_script = false;
    cfg.enable_js = false;
    cfg.fixed_delta_time = 0.0f;

    if (!engine.initialize(cfg))
    {
        std::fprintf(stderr, "Failed to initialize Genesis-Render on backend %s\n",
                     RHI::backendTypeName(opt.backend));
        return 2;
    }

    std::shared_ptr<ModelData> model = ResourceIO::loadModel(opt.input);
    if (!model)
    {
        std::fprintf(stderr, "Failed to load GLB model: %s\n", opt.input.c_str());
        return 3;
    }

    applyClayFallback(*model);

    uint32_t num_frames = 1;
    float glb_fps = kDefaultFps;
    detectAnimationTiming(*model, num_frames, glb_fps);
    const float out_fps = (opt.fps_override > 0.0f) ? opt.fps_override : glb_fps;
    const std::string clip_name = model->animations.empty() ? std::string() : model->animations.front()->name;
    const float clip_duration = (!model->animations.empty() && model->animations.front())
        ? model->animations.front()->duration
        : 0.0f;

    ECS::Entity entity = engine.spawnModel(model, "animated_asset", Math::Vec3(0.0f), 1.0f);
    if (!entity.valid())
    {
        std::fprintf(stderr, "Failed to spawn model entity\n");
        return 4;
    }
    if (!clip_name.empty())
    {
        if (Animation::AnimationPlayer *player = engine.animation().player(engine.world(), entity))
        {
            player->play(clip_name, 0.0f);
            player->pause(true);
        }
    }

    std::vector<Math::Vec3> points = collectAnimationPoints(
        engine.world(), engine.animation(), entity, *model, clip_name, num_frames, clip_duration);

    const float az = Math::toRadians(opt.azimuth);
    const float el = Math::toRadians(opt.elevation);
    const Math::Vec3 view(std::sin(az) * std::cos(el), std::sin(el), std::cos(az) * std::cos(el));

    Math::Vec3 target;
    float distance = 3.0f;
    float radius = 1.0f;
    fitCamera(points, view, kFovDegrees, kCameraMargin, target, distance, radius);

    {
        ECS::Entity cam_e = engine.world().createEntity("StudioCamera");
        ECS::TransformComponent t;
        t.position = target + view * distance;
        t.rotation = Math::Quat::lookRotation(target - t.position, Math::Vec3(0.0f, 1.0f, 0.0f));
        engine.world().addComponent<ECS::TransformComponent>(cam_e, t);

        ECS::CameraComponent cam;
        cam.active = true;
        cam.fov_degrees = kFovDegrees;
        cam.near_plane = std::max(1e-4f, 0.01f * distance);
        cam.far_plane = std::max(10.0f, 10.0f * distance);
        cam.aspect_override = 1.0f;
        engine.world().addComponent<ECS::CameraComponent>(cam_e, cam);
    }

    const float cos_az = std::cos(az);
    const float sin_az = std::sin(az);
    const float scales[2] = {opt.key_scale, opt.fill_scale};
    for (int i = 0; i < 2; ++i)
    {
        const Math::Vec3 d = kStudioLights[i].toward;
        Math::Vec3 toward(d.x * cos_az + d.z * sin_az, d.y, -d.x * sin_az + d.z * cos_az);
        toward = Math::normalize(toward);
        Math::Vec3 travel = -toward;
        Math::Vec3 up = std::fabs(travel.y) > 0.98f ? Math::Vec3(0.0f, 0.0f, 1.0f) : Math::Vec3(0.0f, 1.0f, 0.0f);

        ECS::Entity le = engine.world().createEntity("StudioLight" + std::to_string(i));
        ECS::TransformComponent lt;
        lt.rotation = Math::Quat::lookRotation(travel, up);
        engine.world().addComponent<ECS::TransformComponent>(le, lt);

        ECS::LightComponent lc;
        lc.type = ECS::LightType::Directional;
        lc.color = Math::Color(1.0f, 1.0f, 1.0f, 1.0f);
        lc.intensity = kStudioLights[i].energy * scales[i];
        lc.cast_shadow = kStudioLights[i].shadow;
        lc.active = true;
        engine.world().addComponent<ECS::LightComponent>(le, lc);
    }

    const float exposure_mul = std::pow(2.0f, opt.exposure_ev);
    auto &rs = engine.render();
    auto &s = rs.settings();
    s.shading_mode = Render::ShadingMode::CookTorrance;
    s.tonemap_mode = Render::TonemapMode::None;
    s.exposure = exposure_mul;
    s.gamma = 0.0f;
    s.saturation = 1.0f;
    s.vignette = 0.0f;
    s.show_skybox = false;
    const float bg = 1.0f / std::max(exposure_mul, 1e-4f);
    s.clear_color = Math::Color(bg, bg, bg, 1.0f);
    s.ambient_color = Math::Color(0.0f, 0.0f, 0.0f, 1.0f);
    s.ambient_intensity = 0.0f;
    s.use_ibl = true;
    s.env_intensity = opt.world_strength;
    s.frustum_culling = false;
    s.draw_text_components = false;

    s.shadows_enabled = opt.shadows;
    s.shadow_map_size = opt.shadow_map_size;
    s.shadow_bias = 0.0015f;
    s.shadow_normal_bias = std::max(0.0005f, 0.005f * radius);
    s.shadow_strength = opt.shadow_strength;
    s.shadow_pcf_radius = opt.shadow_pcf;

    if (opt.ssao)
    {
        s.framegraph = true;
        s.fg_shadows = opt.shadows;
        s.fg_ssao = true;
        s.fg_bloom = false;
        s.ssao_radius = std::max(0.02f, 0.12f * radius);
        s.ssao_bias = std::max(0.001f, 0.008f * radius);
        s.ssao_intensity = 0.75f;
        s.ssao_power = 1.5f;
    }
    else
    {
        s.framegraph = false;
    }

    Render::RenderSystem::IblBakeSettings ibl_cfg;
    ibl_cfg.cubemap_size = 64;
    ibl_cfg.irradiance_size = 32;
    ibl_cfg.prefiltered_size = 64;
    ibl_cfg.brdf_lut_size = 128;
    ibl_cfg.prefilter_samples = 64;
    ibl_cfg.brdf_samples = 256;
    if (!rs.bakeSolidIBL(Math::Color(1.0f, 1.0f, 1.0f, 1.0f), ibl_cfg))
    {
        std::fprintf(stderr, "Failed to bake white studio IBL\n");
        return 5;
    }

    std::ofstream raw_stream;
    if (!opt.raw_out.empty())
    {
        std::filesystem::path rp(opt.raw_out);
        if (rp.has_parent_path()) std::filesystem::create_directories(rp.parent_path());
        raw_stream.open(opt.raw_out, std::ios::binary | std::ios::trunc);
        if (!raw_stream)
        {
            std::fprintf(stderr, "Failed to open raw output: %s\n", opt.raw_out.c_str());
            return 6;
        }
        raw_stream.write(reinterpret_cast<const char *>(&opt.size), sizeof(uint32_t));
        raw_stream.write(reinterpret_cast<const char *>(&opt.size), sizeof(uint32_t));
        raw_stream.write(reinterpret_cast<const char *>(&num_frames), sizeof(uint32_t));
        raw_stream.write(reinterpret_cast<const char *>(&out_fps), sizeof(float));
    }
    if (!opt.png_dir.empty())
        std::filesystem::create_directories(opt.png_dir);

    std::fprintf(stdout,
                 "Genesis-Render on %s (%s): %u frames @ %.3f fps, %ux%u (SSAA %ux)\n",
                 engine.device()->info().device_name.c_str(),
                 RHI::backendTypeName(engine.device()->backend()),
                 num_frames, out_fps, opt.size, opt.size, opt.ssaa);
    std::fflush(stdout);

    std::vector<uint8_t> rgba, rgb, png_rgba;
    for (uint32_t f = 0; f < num_frames; ++f)
    {
        const float t = (num_frames > 1) ? clip_duration * ((float)f / (float)(num_frames - 1)) : 0.0f;
        evaluateAtTime(engine.world(), engine.animation(), entity, clip_name, t);

        uint32_t w = 0, h = 0;
        if (!rs.renderAndCapture(engine.world(), 0.0f, rgba, w, h) || rgba.empty())
        {
            std::fprintf(stderr, "renderAndCapture failed on frame %u\n", f);
            return 7;
        }

        downsampleLinearRgbaToRgb(rgba, w, h, opt.size, opt.size, opt.ssaa, rgb);

        if (raw_stream.is_open())
            raw_stream.write(reinterpret_cast<const char *>(rgb.data()), (std::streamsize)rgb.size());

        if (!opt.png_dir.empty())
        {
            png_rgba.resize((size_t)opt.size * opt.size * 4);
            for (size_t i = 0, n = (size_t)opt.size * opt.size; i < n; ++i)
            {
                png_rgba[i * 4 + 0] = rgb[i * 3 + 0];
                png_rgba[i * 4 + 1] = rgb[i * 3 + 1];
                png_rgba[i * 4 + 2] = rgb[i * 3 + 2];
                png_rgba[i * 4 + 3] = 255;
            }
            char fname[64];
            std::snprintf(fname, sizeof(fname), "frame_%04u.png", f);
            ResourceIO::writeImagePNG((std::filesystem::path(opt.png_dir) / fname).string(),
                                      opt.size, opt.size, png_rgba.data());
        }
    }

    if (raw_stream.is_open()) raw_stream.close();
    engine.shutdown();
    return 0;
}
