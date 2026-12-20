#include "vision/vision_system.hpp"
#include "vision/vision_background.hpp"
#include "vision/vision_stream.hpp"
#include "renderer/render_system.hpp"

#include <algorithm>
#include <chrono>

namespace Genesis::Vision
{
    using Capture = ECS::CameraCaptureComponent;
    using Face = ECS::FaceTrackerComponent;
    using Hand = ECS::HandTrackerComponent;
    using Clock = std::chrono::steady_clock;

    namespace
    {
        ECS::Entity activeSource(ECS::World &world, bool &conflict)
        {
            ECS::Entity active;
            world.each<Capture>([&](ECS::Entity e, Capture &c) {
                if (!c.enabled || !c.tree_visible) return;
                if (active.valid()) conflict = true;
                active = e;
            });
            return conflict ? ECS::nullEntity() : active;
        }

        void clearCapture(Capture &c, const char *status)
        {
            c.status = status;
            c.live = false;
            c.frame_id = c.frame_width = c.frame_height = 0;
        }

        void clearTracking(ECS::World &world)
        {
            world.each<Face>([](ECS::Entity, Face &f) { updateFace(f, {}, 0, false, 1, 1); });
            world.each<Hand>([](ECS::Entity, Hand &h) { updateHand(h, {}, 0, false, 1, 1, 0); });
        }

        bool sameStream(const StreamConfig &a, const StreamConfig &b)
        {
            return a.device == b.device && a.width == b.width && a.height == b.height &&
                   a.fps == b.fps && a.inference_fps == b.inference_fps &&
                   a.face == b.face && a.hands == b.hands;
        }
    }

    struct VisionSystem::State
    {
        Render::RenderSystem *renderer = nullptr;
        bool interactive = false;
        ECS::Entity granted;
        uint64_t world_revision = 0, capture_revision = 0;
        int granted_device = -1;
        StreamConfig config;
        std::unique_ptr<VisionStream> stream;
        std::unique_ptr<VisionBackground> background;
        CameraFrame frame;
        VisionResult result;
        uint64_t serial = 0;
        bool replay = false, pending = false, mirror = false;
        float aspect = 0, age = 0;
        Clock::time_point last_result{}, last_frame{};
    };

    VisionSystem::VisionSystem(Render::RenderSystem *renderer, bool interactive) : state_(new State)
    {
        state_->renderer = renderer;
        state_->interactive = interactive;
    }

    VisionSystem::~VisionSystem() = default;

    Capture *VisionSystem::requested(ECS::World &world)
    {
        bool conflict = false;
        auto source = activeSource(world, conflict);
        return source.valid() ? world.getComponent<Capture>(source) : nullptr;
    }

    bool VisionSystem::allowCamera(ECS::World &world, const std::string &model_dir)
    {
        if (cameraAllowed()) stop(world);
        if (!state_->interactive || world.simulationSuspended()) return false;
        bool conflict = false;
        state_->granted = activeSource(world, conflict);
        if (!cameraAllowed()) return false;
        state_->world_revision = world.clearRevision();
        state_->capture_revision = world.pool<Capture>()->revision();
        state_->granted_device = world.getComponent<Capture>(state_->granted)->device;
        state_->config.model_dir = model_dir;
        return cameraAllowed();
    }

    bool VisionSystem::cameraAllowed() const { return state_->granted.valid(); }

    void VisionSystem::stop(ECS::World &world)
    {
        auto &s = *state_;
        if (!s.replay && !cameraAllowed() && !s.stream) return;
        if (s.background) s.background->clear();
        s.background.reset();
        s.stream.reset();
        s.frame = {};
        s.result = {};
        s.granted = {};
        s.pending = s.replay = false;
        s.serial = 0;
        s.age = s.aspect = 0;
        world.each<Capture>([](ECS::Entity, Capture &c) { clearCapture(c, "idle"); });
        clearTracking(world);
    }

    bool VisionSystem::submitReplay(CameraFrame frame, VisionResult result)
    {
        auto &s = *state_;
        if (s.interactive || !frame.width || !frame.height || frame.width > 4096 || frame.height > 4096 ||
            frame.rgba.size() != size_t(frame.width) * frame.height * 4) return false;
        frame.serial = s.serial + 1;
        s.frame = std::move(frame);
        s.result = std::move(result);
        s.pending = s.replay = true;
        return true;
    }

    void VisionSystem::update(ECS::World &world, float dt)
    {
        auto &s = *state_;
        // The common path for games without Vision must not allocate a component pool.
        const auto *pool = static_cast<const ECS::World &>(world).pool<Capture>();
        if (!pool || !pool->count())
        {
            if (cameraAllowed() || s.replay) stop(world);
            return;
        }
        bool conflict = false;
        const auto active = activeSource(world, conflict);
        if (cameraAllowed() && (active != s.granted || world.clearRevision() != s.world_revision ||
                pool->revision() != s.capture_revision ||
                world.getComponent<Capture>(active)->device != s.granted_device)) stop(world);
        if (!active.valid() && s.replay) stop(world);
        if (!active.valid() || (!cameraAllowed() && !s.replay))
        {
            world.each<Capture>([&](ECS::Entity, Capture &c) {
                clearCapture(c, !c.enabled || !c.tree_visible ? "disabled" :
                                conflict ? "multiple cameras" : s.interactive ? "consent" : "offline");
            });
            return;
        }

        auto &c = *world.getComponent<Capture>(active);
        const auto &name = world.entityName(active);
        auto matches = [&](const auto &tracker) {
            return tracker.enabled && (tracker.source.empty() || tracker.source == name);
        };
        bool fresh = false;
        const auto now = Clock::now();
        uint64_t previous = s.serial;
        if (s.replay)
        {
            fresh = s.pending;
            if (fresh) s.serial = s.frame.serial;
            s.pending = false;
            c.status = "replay";
        }
        else
        {
            StreamConfig next;
            next.device = std::clamp(c.device, 0, 63);
            next.width = std::clamp(c.width, 160, 3840);
            next.height = std::clamp(c.height, 120, 2160);
            next.fps = std::clamp(c.fps, 1, 60);
            next.inference_fps = std::clamp(c.inference_fps, 1, next.fps);
            world.each<Face>([&](ECS::Entity, Face &f) { next.face |= matches(f); });
            world.each<Hand>([&](ECS::Entity, Hand &h) { next.hands |= matches(h); });
            if (!s.stream || !sameStream(s.config, next))
            {
                s.stream.reset();
                if (s.background) s.background->clear();
                clearTracking(world);
                clearCapture(c, "starting");
                s.frame = {};
                previous = s.serial = 0;
                s.result = {};
                next.model_dir = s.config.model_dir;
                s.config = std::move(next);
                s.stream = std::make_unique<VisionStream>(s.config);
            }
            fresh = s.stream->poll(s.frame, s.result, s.serial, c.status);
        }
        if (fresh) s.last_frame = now;
        if (fresh || c.frame_id != s.frame.serial)
        {
            c.frame_id = s.frame.serial;
            c.frame_width = s.frame.width;
            c.frame_height = s.frame.height;
        }
        const bool available = c.frame_id && (s.replay || now - s.last_frame < std::chrono::seconds(1));
        c.live = available && !s.replay && c.status == "live";
        if (!available && c.frame_id && c.status == "live") c.status = "stalled";
        const float aspect = s.renderer ? float(s.renderer->logicalWidth()) /
                                              std::max(1u, s.renderer->logicalHeight()) : 1.f;
        const bool remap = aspect != s.aspect || c.mirror != s.mirror;
        s.aspect = aspect;
        s.mirror = c.mirror;
        if (s.renderer && c.background && available)
        {
            const bool upload = fresh || remap || !s.background;
            if (!s.background) s.background = std::make_unique<VisionBackground>(*s.renderer);
            if (upload) s.background->present(s.frame, c.mirror);
        }
        else if (s.background)
        {
            s.background->clear();
            s.background.reset();
        }

        // A held expression must expire even if the camera or inference stalls.
        const bool sample = s.serial && s.serial != previous;
        s.age += dt;
        if (sample) s.last_result = now;
        if (!available || !s.serial || (!sample && (s.replay ? s.age > 0.25f :
                now - s.last_result > std::chrono::milliseconds(250))))
        {
            clearTracking(world);
            return;
        }
        const float image_aspect = float(c.frame_width) / std::max(1, c.frame_height);
        world.each<Face>([&](ECS::Entity, Face &f) {
            if (!matches(f)) updateFace(f, {}, 0, false, 1, 1);
            else if (sample || remap || f.frame_id != s.serial)
                updateFace(f, s.result, s.serial, c.mirror, image_aspect, aspect);
            else f.blink = false;
        });
        world.each<Hand>([&](ECS::Entity, Hand &h) {
            if (!matches(h)) updateHand(h, {}, 0, false, 1, 1, 0);
            else if (sample || remap || h.frame_id != s.serial)
                updateHand(h, s.result, s.serial, c.mirror, image_aspect, aspect, s.age);
        });
        if (sample) s.age = 0;
    }
}
