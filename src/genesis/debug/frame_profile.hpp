#pragma once

#ifdef GENESIS_ENABLE_TRACY
#include <tracy/Tracy.hpp>
#endif

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Genesis::Profile
{
    using Clock = std::chrono::steady_clock;
    inline double elapsed(Clock::time_point start)
    {
        return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    }

    // The first group partitions tick(). Detail counters can overlap these stages.
    enum Metric
    {
        Input, Resize, Assets, UI, Acquire, SceneLoad, Update, Render, Submit, Editor,
        Fence, Drawable, Present, Idle, TransferWait, Readback, Upload, Import, Shader, Pipeline, Preview, Count
    };
    inline constexpr const char *labels[] = {
        "Events", "Resize", "Assets", "UI build", "Begin frame", "Scene load", "Simulation", "Render CPU",
        "End frame", "Editor tasks", "Frame fence", "Acquire image", "Present call", "Wait idle",
        "Transfer wait", "Readback", "Upload", "Asset import", "Shader creation", "Pipeline creation", "Preview copy"
    };
    static_assert(sizeof(labels) / sizeof(*labels) == Count);
    struct Counter
    {
        double ms = 0;
        uint32_t calls = 0;
        uint64_t units = 0;
    };

    constexpr unsigned maxPasses = 128;
    // Each submission retains its own result even if the user clears the history
    // or closes the editor. Only the GPU completion path writes these numbers.
    struct GPU
    {
        std::atomic<bool> ready{false};
        double ms = -1;
        std::array<double, maxPasses> passes;
        GPU() { passes.fill(-1); }
    };
    struct Pass
    {
        std::string name;
        uint32_t node;
        double ms;
        bool preview;
        Metric longest_wait = Count;
        double wait_ms = 0;
    };
    struct Frame
    {
        uint64_t index = 0; // set only after successful submission
        double wall_ms = 0;
        std::string workspace;
        bool tracy_connected = false;
        std::array<Counter, Count> counters{};
        std::vector<Pass> passes;
        std::shared_ptr<GPU> gpu;
        const char *gpu_note = "No GPU timestamp provider";
        std::string import_path;
        unsigned dropped = 0;
        int active_pass = -1;
        bool raster = false;
        using Timestamp = void (*)(void *, unsigned, bool);
        Timestamp timestamp = nullptr;
        void *context = nullptr;
        Clock::time_point pass_start;

        void beginPass(const std::string &name, uint32_t node, bool preview = false, bool render_pass = true)
        {
            if (passes.size() >= maxPasses) { ++dropped; return; }
            active_pass = int(passes.size());
            passes.push_back({name, node, 0, preview});
            raster = render_pass;
            if (timestamp) timestamp(context, active_pass, true);
            pass_start = Clock::now();
        }
        void endPass()
        {
            if (active_pass < 0) return;
            passes[active_pass].ms = elapsed(pass_start);
            if (timestamp) timestamp(context, active_pass, false);
            active_pass = -1;
        }
        const GPU *result() const { return gpu && gpu->ready.load() ? gpu.get() : nullptr; }
    };

    // Engine::tick joins an outer editor capture, or owns a standalone
    // runtime frame when Tracy is attached. Both consumers use the same Frame.
    inline thread_local Frame *current = nullptr;
    bool tracyConnected();
    const char *tracyStatus();
    void flushTraceResults();

    class Capture
    {
    public:
        explicit Capture(std::shared_ptr<Frame> sample = {});
        Capture(const Capture &) = delete;
        Capture &operator=(const Capture &) = delete;
        void finish();
        ~Capture() { finish(); }
    private:
        std::shared_ptr<Frame> frame_;
        Clock::time_point start_;
#ifdef GENESIS_ENABLE_TRACY
        uint64_t session_ = 0;
#endif
    };

    // Tracy retains the address of each source location. Keep it static at
    // the actual call site, including when several backends share a metric.
    struct Site
    {
        Metric metric;
#ifdef GENESIS_ENABLE_TRACY
        tracy::SourceLocationData location;
#endif
    };

#ifdef GENESIS_ENABLE_TRACY
    inline constexpr const char *zoneName(Metric metric)
    {
        constexpr const char *stages[] = {
            "Input/pollEvents", "Swapchain/resize", "Assets/update", "UI/build (ImGui)",
            "RHI/beginFrame", "Scene/deferredLoad", "ECS/world.update", "Render/renderFrame",
            "RHI/endFrame+present", "Editor/tasks"
        };
        static_assert(sizeof(stages) / sizeof(*stages) == Fence);
        return metric < Fence ? stages[metric] : labels[metric];
    }
#define GS_PROFILE_SITE(id) []() -> const ::Genesis::Profile::Site & {                  \
    constexpr auto metric = ::Genesis::Profile::id;                                     \
    static constexpr ::Genesis::Profile::Site site{metric,                              \
        {::Genesis::Profile::zoneName(metric), #id, __FILE__, __LINE__, 0}};             \
    return site;                                                                         \
}()
#else
#define GS_PROFILE_SITE(id) ::Genesis::Profile::Site{::Genesis::Profile::id}
#endif
#define GS_PROFILE_SCOPE(id) ::Genesis::Profile::Scope timing(GS_PROFILE_SITE(id))
    struct Scope
    {
#ifdef GENESIS_ENABLE_TRACY
        tracy::ScopedZone zone;
#endif
        Counter *counter;
        Metric kind;
        Clock::time_point start;
        explicit Scope(const Site &site, uint64_t units = 0)
            :
#ifdef GENESIS_ENABLE_TRACY
              zone(&site.location, TRACY_CALLSTACK),
#endif
              counter(current ? &current->counters[site.metric] : nullptr), kind(site.metric)
        {
            if (counter)
            {
                ++counter->calls;
                counter->units += units;
                start = Clock::now();
            }
        }
        ~Scope()
        {
            if (!counter) return;
            const double ms = elapsed(start);
            counter->ms += ms;
            if (kind < Fence || kind > Readback || !current || current->active_pass < 0) return;
            auto &pass = current->passes[current->active_pass];
            if (ms > pass.wait_ms)
            {
                pass.wait_ms = ms;
                pass.longest_wait = kind;
            }
        }
    };
    template<class F> inline auto measure(const Site &site, F fn)
    {
        Scope scope(site);
        return fn();
    }
}
