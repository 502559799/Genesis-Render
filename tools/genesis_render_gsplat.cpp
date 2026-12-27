/*
 * Genesis Render - Headless 3D/4D Gaussian Splatting renderer
 *
 * Renders a single .ply or a folder of animated .ply frames (e.g. ActionMeshV2's
 * gaussians/frame_###.ply) on pure white using Genesis-Render's 4-backend
 * anisotropic EWA 3DGS shader (scene/gaussian_splat), matching gsplat's framing,
 * projection, premultiplied compositing, and color reproduction.
 */
#include "engine/engine.hpp"
#include "foundation_layer/genesis_log.hpp"
#include "renderer/gaussian_splat.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

using namespace Genesis;

namespace
{
    constexpr float kDefaultFps = 24.0f;
    constexpr float kFovDegrees = 40.0f;
    constexpr float kCameraMargin = 1.1f;
    constexpr float kMinFramingOpacity = 0.1f;
    constexpr size_t kFramingStride = 16;

    struct Options
    {
        std::string input;
        std::string raw_out;
        std::string png_dir;
        float azimuth = 0.0f;
        float elevation = 10.0f;
        uint32_t size = 512;
        float fps = kDefaultFps;
        uint32_t ssaa = 1;
        float eps2d = 0.3f;
        float size_scale = 1.0f;
        float opacity_scale = 1.0f;
#if defined(__APPLE__)
        RHI::BackendType backend = RHI::BackendType::Metal;
#else
        RHI::BackendType backend = RHI::BackendType::Vulkan;
#endif
        Render::GaussianComputeMode compute_mode = Render::GaussianComputeMode::Auto;
        bool verbose = false;
    };

    void printUsage(const char *prog)
    {
        std::fprintf(stderr,
                     "Usage: %s --input <ply_dir|file.ply> [--raw-out <file.rgb>] [--png-dir <dir>]\n"
                     "          [--azimuth deg] [--elevation deg] [--size px] [--fps rate]\n"
                     "          [--ssaa 1|2] [--eps2d 0.3] [--size-scale 1.0] [--opacity-scale 1.0]\n"
                     "          [--backend metal|vulkan|gl|webgpu] [--compute auto|gpu|cpu] [--verbose]\n",
                     prog);
    }

    bool parseArgs(int argc, char **argv, Options &opt)
    {
        for (int i = 1; i < argc; ++i)
        {
            std::string a = argv[i];
            auto next = [&]() -> std::string { return (i + 1 < argc) ? std::string(argv[++i]) : std::string(); };
            if (a == "-h" || a == "--help") { printUsage(argv[0]); return false; }
            else if (a == "--input") opt.input = next();
            else if (a == "--raw-out") opt.raw_out = next();
            else if (a == "--png-dir") opt.png_dir = next();
            else if (a == "--azimuth") opt.azimuth = std::stof(next());
            else if (a == "--elevation") opt.elevation = std::stof(next());
            else if (a == "--size") opt.size = (uint32_t)std::max(16, std::stoi(next()));
            else if (a == "--fps") opt.fps = std::stof(next());
            else if (a == "--ssaa") opt.ssaa = (uint32_t)std::clamp(std::stoi(next()), 1, 4);
            else if (a == "--eps2d") opt.eps2d = std::stof(next());
            else if (a == "--size-scale") opt.size_scale = std::stof(next());
            else if (a == "--opacity-scale") opt.opacity_scale = std::stof(next());
            else if (a == "--compute")
            {
                std::string m = next();
                if (m == "auto") opt.compute_mode = Render::GaussianComputeMode::Auto;
                else if (m == "gpu") opt.compute_mode = Render::GaussianComputeMode::Gpu;
                else if (m == "cpu") opt.compute_mode = Render::GaussianComputeMode::Cpu;
                else { std::fprintf(stderr, "Unknown compute mode: %s\n", m.c_str()); return false; }
            }
            else if (a == "--verbose") opt.verbose = true;
            else if (a == "--backend")
            {
                std::string b = next();
                if (b == "gl" || b == "opengl") opt.backend = RHI::BackendType::OpenGL;
                else if (b == "vk" || b == "vulkan") opt.backend = RHI::BackendType::Vulkan;
                else if (b == "metal" || b == "mtl") opt.backend = RHI::BackendType::Metal;
                else if (b == "webgpu" || b == "wgpu") opt.backend = RHI::BackendType::WebGPU;
                else { std::fprintf(stderr, "Unknown backend: %s\n", b.c_str()); return false; }
            }
            else { std::fprintf(stderr, "Unknown argument: %s\n", a.c_str()); return false; }
        }
        if (opt.input.empty()) { printUsage(argv[0]); return false; }
        return true;
    }

    std::vector<std::string> collectPlyPaths(const std::string &input)
    {
        namespace fs = std::filesystem;
        std::vector<std::string> paths;
        if (fs::is_regular_file(input))
        {
            paths.push_back(input);
            return paths;
        }
        if (!fs::is_directory(input)) return paths;
        std::vector<std::string> names;
        for (const auto &entry : fs::directory_iterator(input))
        {
            if (!entry.is_regular_file()) continue;
            std::string name = entry.path().filename().string();
            auto hasExt = [&](const char *ext) {
                const size_t elen = std::strlen(ext);
                if (name.size() <= elen) return false;
                for (size_t i = 0; i < elen; ++i)
                    if (std::tolower((unsigned char)name[name.size() - elen + i]) != ext[i]) return false;
                return true;
            };
            if (hasExt(".ply") || hasExt(".splat") || hasExt(".spz"))
                names.push_back(name);
        }
        std::sort(names.begin(), names.end(), [](const std::string &a, const std::string &b)
        {
            if (a.size() != b.size()) return a.size() < b.size();
            return a < b;
        });
        for (const std::string &n : names)
            paths.push_back((fs::path(input) / n).string());
        return paths;
    }

    void fitCamera(const std::vector<Math::Vec3> &points,
                   const Math::Vec3 &view,
                   float fov_deg,
                   float margin,
                   Math::Vec3 &out_target,
                   float &out_distance)
    {
        if (points.empty())
        {
            out_target = Math::Vec3(0.0f);
            out_distance = 3.0f;
            return;
        }
        Math::Vec3 right = Math::normalize(Math::cross(Math::Vec3(0.0f, 1.0f, 0.0f), view));
        Math::Vec3 up = Math::cross(view, right);

        float min_x = std::numeric_limits<float>::infinity(), max_x = -min_x;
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

    void downsampleRgbaToRgb(const std::vector<uint8_t> &src,
                             uint32_t sw, uint32_t sh,
                             uint32_t dw, uint32_t dh,
                             uint32_t ssaa,
                             std::vector<uint8_t> &dst)
    {
        dst.resize((size_t)dw * dh * 3u);
        if (ssaa <= 1u || (sw == dw && sh == dh))
        {
            for (size_t i = 0, n = (size_t)dw * dh; i < n; ++i)
            {
                dst[i * 3 + 0] = src[i * 4 + 0];
                dst[i * 3 + 1] = src[i * 4 + 1];
                dst[i * 3 + 2] = src[i * 4 + 2];
            }
            return;
        }
        const float inv = 1.0f / (float)(ssaa * ssaa);
        for (uint32_t y = 0; y < dh; ++y)
        {
            for (uint32_t x = 0; x < dw; ++x)
            {
                float r = 0.0f, g = 0.0f, b = 0.0f;
                for (uint32_t sy = 0; sy < ssaa; ++sy)
                {
                    const uint32_t py = std::min(sh - 1u, y * ssaa + sy);
                    for (uint32_t sx = 0; sx < ssaa; ++sx)
                    {
                        const uint32_t px = std::min(sw - 1u, x * ssaa + sx);
                        const size_t idx = ((size_t)py * sw + px) * 4u;
                        r += src[idx + 0]; g += src[idx + 1]; b += src[idx + 2];
                    }
                }
                const size_t o = ((size_t)y * dw + x) * 3u;
                dst[o + 0] = (uint8_t)std::lround(r * inv);
                dst[o + 1] = (uint8_t)std::lround(g * inv);
                dst[o + 2] = (uint8_t)std::lround(b * inv);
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

    const std::vector<std::string> ply_paths = collectPlyPaths(opt.input);
    if (ply_paths.empty())
    {
        std::fprintf(stderr, "No 3DGS (.ply/.splat/.spz) files found at: %s\n", opt.input.c_str());
        return 2;
    }

    std::vector<Gaussian::GaussianSplatCloud> frames(ply_paths.size());
    std::vector<Math::Vec3> framing_points;
    for (size_t i = 0; i < ply_paths.size(); ++i)
    {
        std::string err;
        if (!frames[i].load(ply_paths[i], &err))
        {
            std::fprintf(stderr, "Failed to load %s: %s\n", ply_paths[i].c_str(), err.c_str());
            return 3;
        }
        size_t kept = 0;
        for (const Gaussian::Splat &s : frames[i].splats())
        {
            if (s.opacity >= kMinFramingOpacity)
            {
                if ((kept % kFramingStride) == 0) framing_points.push_back(s.position);
                ++kept;
            }
        }
    }

    const float az = Math::toRadians(opt.azimuth);
    const float el = Math::toRadians(opt.elevation);
    const Math::Vec3 view(std::cos(el) * std::sin(az), std::sin(el), std::cos(el) * std::cos(az));
    Math::Vec3 target;
    float distance = 3.0f;
    fitCamera(framing_points, view, kFovDegrees, kCameraMargin, target, distance);

    const uint32_t render_size = opt.size * opt.ssaa;
    Engine engine;
    EngineConfig cfg;
    cfg.app_name = "GenesisRenderGsplat";
    cfg.width = render_size;
    cfg.height = render_size;
    cfg.backend = opt.backend;
    cfg.headless = true;
    cfg.vsync = false;
    cfg.enable_ui = false;
    cfg.enable_audio = false;
    cfg.enable_script = false;
    cfg.enable_js = false;
    if (!engine.initialize(cfg))
    {
        std::fprintf(stderr, "Failed to initialize Genesis-Render on backend %s\n",
                     RHI::backendTypeName(opt.backend));
        return 4;
    }

    {
        ECS::Entity cam_e = engine.world().createEntity("GsplatCamera");
        ECS::TransformComponent t;
        t.position = target + view * distance;
        t.rotation = Math::Quat::lookRotation(target - t.position, Math::Vec3(0.0f, 1.0f, 0.0f));
        engine.world().addComponent<ECS::TransformComponent>(cam_e, t);

        ECS::CameraComponent cam;
        cam.active = true;
        cam.fov_degrees = kFovDegrees;
        cam.near_plane = 0.001f;
        cam.far_plane = std::max(50.0f, 20.0f * distance);
        cam.aspect_override = 1.0f;
        engine.world().addComponent<ECS::CameraComponent>(cam_e, cam);
    }

    auto &rs = engine.render();
    auto &rs_cfg = rs.settings();
    rs_cfg.tonemap_mode = Render::TonemapMode::None;
    rs_cfg.exposure = 1.0f;
    rs_cfg.gamma = 1.0f;
    rs_cfg.saturation = 1.0f;
    rs_cfg.vignette = 0.0f;
    rs_cfg.show_skybox = false;
    rs_cfg.use_ibl = false;
    rs_cfg.shadows_enabled = false;
    rs_cfg.framegraph = false;
    rs_cfg.gaussian_compute_mode = opt.compute_mode;
    rs_cfg.draw_text_components = false;
    rs_cfg.clear_color = Math::Color(1.0f, 1.0f, 1.0f, 1.0f);

    Gaussian::SplatSettings sset = Gaussian::SplatSettings::gsplatExact();
    sset.eps2d = opt.eps2d;
    sset.size_scale = opt.size_scale;
    sset.opacity_scale = opt.opacity_scale;

    const uint32_t num_frames = (uint32_t)frames.size();
    std::ofstream raw_stream;
    if (!opt.raw_out.empty())
    {
        std::filesystem::path rp(opt.raw_out);
        if (rp.has_parent_path()) std::filesystem::create_directories(rp.parent_path());
        raw_stream.open(opt.raw_out, std::ios::binary | std::ios::trunc);
        if (!raw_stream) { std::fprintf(stderr, "Cannot open raw output: %s\n", opt.raw_out.c_str()); return 5; }
        raw_stream.write(reinterpret_cast<const char *>(&opt.size), sizeof(uint32_t));
        raw_stream.write(reinterpret_cast<const char *>(&opt.size), sizeof(uint32_t));
        raw_stream.write(reinterpret_cast<const char *>(&num_frames), sizeof(uint32_t));
        raw_stream.write(reinterpret_cast<const char *>(&opt.fps), sizeof(float));
    }
    if (!opt.png_dir.empty())
        std::filesystem::create_directories(opt.png_dir);

    std::fprintf(stdout,
                 "Genesis-Render 3DGS on %s (%s): %u frames (%zu splats/frame) @ %.3f fps, %ux%u (SSAA %ux)\n",
                 engine.device()->info().device_name.c_str(),
                 RHI::backendTypeName(engine.device()->backend()),
                 num_frames, frames[0].count(), opt.fps, opt.size, opt.size, opt.ssaa);
    std::fflush(stdout);

    engine.world().update(0.0f);

    std::vector<uint8_t> rgba, rgb, png_rgba;
    for (uint32_t f = 0; f < num_frames; ++f)
    {
        rs.submitGaussianCloud(&frames[f], sset);
        uint32_t w = 0, h = 0;
        if (!rs.renderAndCapture(engine.world(), 0.0f, rgba, w, h) || rgba.empty())
        {
            std::fprintf(stderr, "renderAndCapture failed on frame %u\n", f);
            return 6;
        }
        downsampleRgbaToRgb(rgba, w, h, opt.size, opt.size, opt.ssaa, rgb);

        if (raw_stream.is_open())
            raw_stream.write(reinterpret_cast<const char *>(rgb.data()), (std::streamsize)rgb.size());
        if (!opt.png_dir.empty())
        {
            png_rgba.resize((size_t)opt.size * opt.size * 4u);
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
