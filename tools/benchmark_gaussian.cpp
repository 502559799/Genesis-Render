// Deterministic end-to-end benchmark. Includes render submission, wait and RGBA readback.
#include "engine/engine.hpp"
#include "foundation_layer/genesis_log.hpp"
#include "renderer/gaussian_splat.hpp"
#include "resource/resource_types.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <random>
#include <sys/resource.h>

using namespace Genesis;
using namespace Genesis::Gaussian;
using Clock = std::chrono::steady_clock;

static double elapsed(Clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

int main(int argc, char **argv)
{
    const bool sequence = argc == 4 && std::string(argv[3]) == "--sequence";
    if (argc != 3 && !sequence)
    {
        std::fprintf(stderr, "Usage: genesis_gaussian_benchmark <scan.spz|dense|sparse|hierarchy> <output-prefix> [--sequence]\n");
        return 1;
    }
    Logger::instance().setMinLevel(LogLevel::Error);
    const std::string scene = argv[1];
    const bool scan = scene != "dense" && scene != "sparse" && scene != "hierarchy";
    EngineConfig cfg;
    cfg.width = scan ? 1920 : 512;
    cfg.height = scan ? 1080 : 512;
    cfg.backend = RHI::BackendType::Metal;
    cfg.headless = true;
    cfg.vsync = false;
    cfg.enable_ui = cfg.enable_audio = cfg.enable_script = cfg.enable_js = false;
    Engine engine;
    if (!engine.initialize(cfg)) return 2;
    auto &world = engine.world();
    auto entity = world.createEntity("Camera");
    world.addComponent<ECS::TransformComponent>(entity, {});
    ECS::CameraComponent cam;
    cam.active = true;
    cam.fov_degrees = 45;
    cam.aspect_override = float(cfg.width) / cfg.height;
    world.addComponent<ECS::CameraComponent>(entity, cam);
    auto &rs = engine.render();
    auto &s = rs.settings();
    s.show_skybox = s.use_ibl = s.draw_text_components = false;
    s.tonemap_mode = Render::TonemapMode::None;
    s.exposure = s.gamma = s.saturation = 1;
    s.vignette = 0;
    s.gaussian_compute_mode = Render::GaussianComputeMode::Gpu;
    GaussianSplatCloud cloud;
    auto start = Clock::now();
    if (scan)
    {
        std::string error;
        if (!cloud.load(scene, &error))
        {
            std::fprintf(stderr, "%s\n", error.c_str());
            return 3;
        }
    }
    else
    {
        std::mt19937 rng(42);
        std::uniform_real_distribution<float> dist(-1, 1);
        // 4097 tiles * 64 bins crosses the 512^2 three-level scan threshold.
        std::vector<Splat> splats(scene == "hierarchy" ? 1048577 : 1000000);
        for (size_t i = 0; i < splats.size(); ++i)
        {
            auto &p = splats[i];
            const float x = 1.5f * dist(rng), y = 1.5f * dist(rng), z = dist(rng);
            p.position = Math::Vec3(x + (scene == "sparse" && i % 10 ? 30.f : 0.f), y, z);
            p.scale = Math::Vec3(0.006f, 0.003f, 0.004f);
            p.color = Math::Color(0.6f, 0.5f, 0.4f, 1);
            p.opacity = 0.5f;
        }
        if (!cloud.setSplats(std::move(splats))) return 3;
    }
    const double load_ms = elapsed(start);
    auto ss = SplatSettings::gsplatExact();
    ss.depth_test = true;
    std::vector<uint8_t> img;
    uint32_t w = 0, h = 0;
    std::vector<double> samples;
    double first_ms = 0;
    std::vector<uint8_t> first_frame;
    std::ofstream frames;
    if (sequence) frames.open(std::string(argv[2]) + ".rgba", std::ios::binary);
    for (int i = -8; i < 60; ++i)
    {
        auto &tf = *world.getComponent<ECS::TransformComponent>(entity);
        const float a = 0.65f * float(i) / 59.f;
        tf.position = scan ? Math::Vec3(1.8f * std::sin(a), 0.65f, 1.8f * std::cos(a)) : Math::Vec3(0, 0, 5);
        tf.rotation = Math::Quat::lookRotation(-tf.position, Math::Vec3(0, 1, 0));
        tf.local_dirty = true;
        world.update(0);
        start = Clock::now();
        rs.submitGaussianCloud(&cloud, ss);
        if (!rs.renderAndCapture(world, 0, img, w, h) || w != cfg.width || h != cfg.height) return 4;
        const double ms = elapsed(start);
        const auto &st = rs.lastGaussianStats();
        if (!st.used_gpu_compute || st.failed)
        {
            std::fprintf(stderr, "GPU failure: %s\n", st.diagnostic.c_str());
            return 5;
        }
        const size_t expected = scene == "sparse" ? 100000 : cloud.count();
        if (!st.visible_known || st.indirect_draws != 1 || st.drawn != st.visible ||
            (!scan && st.drawn != expected) || st.gpu_buffer_bytes > st.gpu_budget_bytes)
        {
            std::fprintf(stderr, "Unexpected draw count or budget at frame %d\n", i);
            return 8;
        }
        if (i == -8) first_ms = ms;
        if (i >= 0) samples.push_back(ms);
        if (sequence && i >= 0 && !frames.write(reinterpret_cast<const char *>(img.data()), img.size()))
            return 6;
        if (scan && i == 0) first_frame = img;
        if (scan && i == 59 && img == first_frame)
        {
            std::fprintf(stderr, "Orbit camera did not move\n");
            return 7;
        }
        if (i == 0 || i == 30 || i == 59)
        {
            const auto path = std::string(argv[2]) + "-" + std::to_string(i) + ".png";
            if (!ResourceIO::writeImagePNG(path, w, h, img.data())) return 6;
            std::printf("frame=%d total=%zu visible=%lld drawn=%zu\n", i, st.total,
                        st.visible_known ? (long long)st.visible : -1LL, st.drawn);
        }
    }
    std::sort(samples.begin(), samples.end());
    std::printf("scene=%s size=%ux%u load_ms=%.3f first_ms=%.3f p50_ms=%.3f p95_ms=%.3f\n",
                scene.c_str(), w, h, load_ms, first_ms, (samples[29] + samples[30]) * 0.5, samples[56]);
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) == 0)
        std::printf("peak_rss_bytes=%ld\n", usage.ru_maxrss); // macOS reports bytes.
    std::printf("gpu_buffer_bytes=%llu\n", (unsigned long long)rs.lastGaussianStats().gpu_buffer_bytes);
    engine.shutdown();
}
