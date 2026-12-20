#pragma once

#include "external/json.hpp"
#include "vision/vision_components.hpp"

#include <stdexcept>
#include <utility>

namespace Genesis::Scene::VisionJson
{
    // Match the host capture limits; the inference rate is capped by the actual frame rate at runtime.
    inline constexpr int max_device = 63, min_width = 160, max_width = 3840, min_height = 120, max_height = 2160;
    inline constexpr int max_fps = 60, max_source_bytes = 255;

    inline int integer(const nlohmann::json &j, const char *field, int fallback, int lo, int hi)
    {
        const auto it = j.find(field);
        if (it == j.end()) return fallback;
        if (it->is_number_integer())
        {
            const double n = it->get<double>();
            if (n >= lo && n <= hi) return static_cast<int>(n);
        }
        throw std::invalid_argument(std::string(field) + " must be an integer in [" +
                                    std::to_string(lo) + ", " + std::to_string(hi) + "]");
    }

    inline std::string source(const nlohmann::json &j)
    {
        auto name = j.value("source", std::string{});
        if (name.size() > max_source_bytes || name.find('\0') != std::string::npos)
            throw std::invalid_argument("invalid camera source name");
        return name; // Empty selects the active capture. Named sources may be forward references.
    }
}

namespace Genesis::ECS
{
    // Only authored settings belong in scenes, prefabs and undo snapshots.
    inline void to_json(nlohmann::json &j, const CameraCaptureComponent &c)
    {
        j = {{"enabled", c.enabled}, {"device", c.device}, {"width", c.width}, {"height", c.height},
             {"fps", c.fps}, {"inference_fps", c.inference_fps}, {"mirror", c.mirror}, {"background", c.background}};
    }

    inline void from_json(const nlohmann::json &j, CameraCaptureComponent &out)
    {
        using namespace Scene::VisionJson;
        if (!j.is_object()) throw std::invalid_argument("camera_capture requires an object");
        CameraCaptureComponent c;
        c.enabled = j.value("enabled", c.enabled);
        c.device = integer(j, "device", c.device, 0, max_device);
        c.width = integer(j, "width", c.width, min_width, max_width);
        c.height = integer(j, "height", c.height, min_height, max_height);
        c.fps = integer(j, "fps", c.fps, 1, max_fps);
        c.inference_fps = integer(j, "inference_fps", c.inference_fps, 1, max_fps);
        c.mirror = j.value("mirror", c.mirror);
        c.background = j.value("background", c.background);
        out = std::move(c);
    }

    inline void to_json(nlohmann::json &j, const FaceTrackerComponent &f)
    {
        j = {{"enabled", f.enabled}, {"source", f.source}, {"pucker_threshold", f.pucker_threshold}};
    }

    inline void from_json(const nlohmann::json &j, FaceTrackerComponent &out)
    {
        if (!j.is_object()) throw std::invalid_argument("face_tracker requires an object");
        FaceTrackerComponent f;
        f.enabled = j.value("enabled", f.enabled);
        f.source = Scene::VisionJson::source(j);
        if (const auto it = j.find("pucker_threshold"); it != j.end())
        {
            if (!it->is_number() || !(*it >= 0 && *it <= 1))
                throw std::invalid_argument("pucker_threshold must be in [0, 1]");
            f.pucker_threshold = it->get<float>();
        }
        out = std::move(f);
    }

    inline void to_json(nlohmann::json &j, const HandTrackerComponent &h)
    {
        j = {{"enabled", h.enabled}, {"source", h.source}, {"hand_index", h.hand_index}};
    }

    inline void from_json(const nlohmann::json &j, HandTrackerComponent &out)
    {
        if (!j.is_object()) throw std::invalid_argument("hand_tracker requires an object");
        HandTrackerComponent h;
        h.enabled = j.value("enabled", h.enabled);
        h.source = Scene::VisionJson::source(j);
        h.hand_index = Scene::VisionJson::integer(j, "hand_index", h.hand_index, 0, 1);
        out = std::move(h);
    }
}

namespace Genesis::Scene::VisionJson
{
    // Preflight and instantiation must select the same alias; canonical keys win.
    template<class T, class Apply>
    void read(const nlohmann::json &components, const char *key, const char *class_name, Apply &apply)
    {
        auto it = components.find(key);
        if (it == components.end()) it = components.find(T::kComponentName);
        if (it == components.end()) it = components.find(class_name);
        if (it == components.end()) return;
        try
        {
            apply(it->get<T>());
        }
        catch (const std::exception &ex)
        {
            throw std::invalid_argument(it.key() + ": " + ex.what());
        }
    }

    template<class Apply>
    void visit(const nlohmann::json &components, Apply apply)
    {
        read<ECS::CameraCaptureComponent>(components, "camera_capture", "CameraCaptureComponent", apply);
        read<ECS::FaceTrackerComponent>(components, "face_tracker", "FaceTrackerComponent", apply);
        read<ECS::HandTrackerComponent>(components, "hand_tracker", "HandTrackerComponent", apply);
    }

    inline void validate(const nlohmann::json &components)
    {
        visit(components, [](const auto &) {});
    }
}
