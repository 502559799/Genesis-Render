#include "editor/core/component_registry.hpp"
#include "editor/core/editor_meta.hpp"
#include "game/world_2d.hpp"
#include "game/multiplayer.hpp"
#include "game/terrain.hpp"
#include "game/ui_layout.hpp"
#include "animation/animation_components.hpp"
#include "audio/audio_components.hpp"
#include "navigation/nav_components.hpp"
#include "navigation/bt_components.hpp"
#include "particles/particle_types.hpp"
#include "scene/vision_json.hpp"

#include <type_traits>

namespace Genesis::Editor
{
    namespace
    {
        using Json = nlohmann::json;
        using Meta = EditorMetaComponent;
        using Transform = ECS::TransformComponent;
        using Light = ECS::LightComponent;
        using Camera = ECS::CameraComponent;
        using GS = ECS::GaussianSplatComponent;
        using Capture = ECS::CameraCaptureComponent;
        namespace Limits = Scene::VisionJson;

        Json number(double lo, double hi, const char *type = "number")
        {
            return {{"type", type}, {"minimum", lo}, {"maximum", hi}};
        }

        Json vectorRule(int n, double lo, double hi)
        {
            return {{"type", "array"}, {"minItems", n}, {"maxItems", n}, {"items", number(lo, hi)}};
        }

        template <class C, class T>
        EditorProperty field(const char *path, T C::*member, Json schema = {{"type", "boolean"}})
        {
            return {path, std::move(schema),
                [member](const ECS::World &world, ECS::Entity e) -> Json {
                    const auto &v = world.getComponent<C>(e)->*member;
                    if constexpr (std::is_same_v<T, Math::Vec2>) return {v.x, v.y};
                    else if constexpr (std::is_same_v<T, Math::Vec3>) return {v.x, v.y, v.z};
                    else if constexpr (std::is_same_v<T, Math::Quat>) return {v.x, v.y, v.z, v.w};
                    else if constexpr (std::is_same_v<T, Math::Color>) return {v.r, v.g, v.b, v.a};
                    else return v;
                },
                [member](ECS::World &world, ECS::Entity e, const Json &j) {
                    auto *component = world.getComponent<C>(e);
                    auto &v = component->*member;
                    if constexpr (std::is_same_v<T, Math::Vec2>) v = Math::Vec2(j[0], j[1]);
                    else if constexpr (std::is_same_v<T, Math::Vec3>) v = Math::Vec3(j[0], j[1], j[2]);
                    else if constexpr (std::is_same_v<T, Math::Quat>)
                    {
                        v.x = j[0]; v.y = j[1]; v.z = j[2]; v.w = j[3];
                    }
                    else if constexpr (std::is_same_v<T, Math::Color>) v = Math::Color(j[0], j[1], j[2], j[3]);
                    else v = j.get<T>();
                    if constexpr (std::is_same_v<C, Transform>) component->local_dirty = true;
                    if constexpr (std::is_same_v<C, ECS::Body2DComponent>) component->started = false;
                    if constexpr (std::is_same_v<C, Meta> && std::is_same_v<T, bool>)
                        if (member == &Meta::visible) syncVisibilityRecursive(world, e);
                }};
        }
    }

    const std::vector<EditorProperty> &editorProperties()
    {
        static const std::vector<EditorProperty> props = {
            {"node.name", {{"type", "string"}, {"minLength", 1}, {"maxBytes", 127}},
                [](const ECS::World &w, ECS::Entity e) { return w.entityName(e); },
                [](ECS::World &w, ECS::Entity e, const Json &j) { w.setEntityName(e, j.get<std::string>()); }},
            field("node.visible", &Meta::visible),
            field("node.locked", &Meta::locked, {{"type", "boolean"}, {"readOnly", true}}),
            field("transform.position", &Transform::position, vectorRule(3, -1e7, 1e7)),
            field("transform.scale", &Transform::scale, vectorRule(3, -1e5, 1e5)),
            field("transform.rotation", &Transform::rotation, vectorRule(4, -1, 1)),
            field("light.intensity", &Light::intensity, number(0, 100)),
            field("light.range", &Light::range, number(0.1, 250)),
            field("light.color", &Light::color, vectorRule(4, 0, 1)),
            field("light.cast_shadow", &Light::cast_shadow),
            field("gaussian_splat.path", &GS::source_path, {{"type", "string"}, {"maxBytes", 4095}}),
            field("gaussian_splat.visible", &GS::visible),
            field("gaussian_splat.size_scale", &GS::size_scale, number(0, 1e6)),
            field("gaussian_splat.opacity_scale", &GS::opacity_scale, number(0, 1e6)),
            field("gaussian_splat.max_screen_radius", &GS::max_screen_radius, number(0, 1e6)),
            field("gaussian_splat.max_splats", &GS::max_splats, number(0, UINT32_MAX, "integer")),
            field("gaussian_splat.lod_distance", &GS::lod_distance, number(0, 1e6)),
            field("gaussian_splat.large_splat_sigma", &GS::large_splat_sigma, number(1.5, 3.33)),
            field("gaussian_splat.sort", &GS::sort),
            field("gaussian_splat.colored", &GS::colored),
            field("gaussian_splat.anisotropic", &GS::anisotropic),
            field("gaussian_splat.evaluate_sh", &GS::evaluate_sh),
            field("gaussian_splat.depth_test", &GS::depth_test),
            field("gaussian_splat.srgb_to_linear", &GS::srgb_to_linear),
            field("gaussian_splat.eps2d", &GS::eps2d, number(0, 1e6)),
            field("gaussian_splat.near_plane", &GS::near_plane, number(0, 1e6)),
            field("gaussian_splat.alpha_cutoff", &GS::alpha_cutoff, number(0, 1)),
            field("gaussian_splat.max_alpha", &GS::max_alpha, number(0, 1)),
            field("gaussian_splat.tint", &GS::tint, vectorRule(4, 0, 1)),
            field("camera.fov", &Camera::fov_degrees, number(15, 130)),
            field("camera.orthographic", &Camera::orthographic),
            field("camera.ortho_size", &Camera::ortho_size, number(0.1, 500)),
            field("camera_capture.enabled", &Capture::enabled),
            field("camera_capture.device", &Capture::device, number(0, Limits::max_device, "integer")),
            field("camera_capture.width", &Capture::width, number(Limits::min_width, Limits::max_width, "integer")),
            field("camera_capture.height", &Capture::height, number(Limits::min_height, Limits::max_height, "integer")),
            field("camera_capture.fps", &Capture::fps, number(1, Limits::max_fps, "integer")),
            field("camera_capture.inference_fps", &Capture::inference_fps, number(1, Limits::max_fps, "integer")),
            field("camera_capture.mirror", &Capture::mirror),
            field("camera_capture.background", &Capture::background),
            field("face_tracker.enabled", &ECS::FaceTrackerComponent::enabled),
            field("face_tracker.source", &ECS::FaceTrackerComponent::source, {{"type", "string"}, {"maxBytes", Limits::max_source_bytes}}),
            field("face_tracker.pucker_threshold", &ECS::FaceTrackerComponent::pucker_threshold, number(0, 1)),
            field("hand_tracker.enabled", &ECS::HandTrackerComponent::enabled),
            field("hand_tracker.source", &ECS::HandTrackerComponent::source, {{"type", "string"}, {"maxBytes", Limits::max_source_bytes}}),
            field("hand_tracker.hand_index", &ECS::HandTrackerComponent::hand_index, number(0, 1, "integer")),
            field("canvas.position", &Meta::canvas_pos, vectorRule(2, -1e7, 1e7)),
            field("terrain3d.enabled", &ECS::Terrain3DComponent::enabled),
            field("terrain3d.collision", &ECS::Terrain3DComponent::collision),
            field("terrain3d.vegetation", &ECS::Terrain3DComponent::vegetation),
            field("terrain3d.seed", &ECS::Terrain3DComponent::seed, number(0, 1000000, "integer")),
            field("terrain3d.radius", &ECS::Terrain3DComponent::radius, number(1, 4, "integer")),
            field("terrain3d.budget", &ECS::Terrain3DComponent::budget, number(1, 12, "integer")),
            field("terrain3d.density", &ECS::Terrain3DComponent::density, number(0, 64, "integer")),
            field("terrain3d.amplitude", &ECS::Terrain3DComponent::amplitude, number(0, 16)),
            field("tilemap.position", &ECS::TileMapComponent::position, vectorRule(2, -1e7, 1e7)),
            field("tilemap.solid", &ECS::TileMapComponent::solid),
            field("tilemap.tile_size", &ECS::TileMapComponent::tile_size, number(1, 4096, "integer")),
            field("camera2d.center", &ECS::Camera2DComponent::center, vectorRule(2, -1e7, 1e7)),
            field("camera2d.zoom", &ECS::Camera2DComponent::zoom, number(0.05, 100)),
            field("camera2d.active", &ECS::Camera2DComponent::active),
            field("camera2d.follow", &ECS::Camera2DComponent::follow, {{"type", "string"}, {"maxBytes", 255}}),
            field("physics2d.position", &ECS::Body2DComponent::position, vectorRule(2, -1e7, 1e7)),
            field("physics2d.size", &ECS::Body2DComponent::size, vectorRule(2, 1, 1e7)),
            field("physics2d.velocity", &ECS::Body2DComponent::velocity, vectorRule(2, -1e7, 1e7)),
            field("physics2d.gravity", &ECS::Body2DComponent::gravity, number(-1e6, 1e6)),
            field("physics2d.dynamic", &ECS::Body2DComponent::dynamic),
            field("physics2d.sensor", &ECS::Body2DComponent::sensor),
            field("ui_layout.offset", &ECS::UILayoutComponent::offset, vectorRule(2, -1e6, 1e6)),
            field("ui_layout.size", &ECS::UILayoutComponent::size, vectorRule(2, 0, 32768)),
            field("ui_layout.padding", &ECS::UILayoutComponent::padding, vectorRule(2, 0, 4096)),
            field("ui_layout.spacing", &ECS::UILayoutComponent::spacing, number(0, 4096)),
            field("ui_layout.flex_grow", &ECS::UILayoutComponent::flex_grow, number(0, 1000)),
            field("ui_layout.clip_children", &ECS::UILayoutComponent::clip_children),
            field("ui_layout.scrollable", &ECS::UILayoutComponent::scrollable),
            field("ui_layout.visible", &ECS::UILayoutComponent::visible),
            field("ui_widget.id", &ECS::UIWidgetComponent::id, {{"type", "string"}, {"maxBytes", 255}}),
            field("ui_widget.text", &ECS::UIWidgetComponent::text, {{"type", "string"}, {"maxBytes", 4096}}),
            field("ui_widget.placeholder", &ECS::UIWidgetComponent::placeholder, {{"type", "string"}, {"maxBytes", 512}}),
            field("ui_widget.checked", &ECS::UIWidgetComponent::checked),
            field("ui_widget.value", &ECS::UIWidgetComponent::value, number(-1e6, 1e6)),
            field("ui_widget.font_size", &ECS::UIWidgetComponent::font_size, number(6, 256)),
            field("ui_widget.interactable", &ECS::UIWidgetComponent::interactable),
            field("particles.enabled", &ECS::ParticleEmitterComponent::enabled),
            field("particles.emitting", &ECS::ParticleEmitterComponent::emitting),
            field("particles.gpu_simulation", &ECS::ParticleEmitterComponent::gpu_simulation),
            field("particles.render_mode", &ECS::ParticleEmitterComponent::render_mode, number(0, 4, "integer")),
            field("particles.mesh_source", &ECS::ParticleEmitterComponent::mesh_source, {{"type", "string"}, {"maxBytes", 255}}),
            field("particles.soft_distance", &ECS::ParticleEmitterComponent::soft_distance, number(0, 100)),
            field("particles.capacity", &ECS::ParticleEmitterComponent::capacity, number(1, 131072, "integer")),
            field("particles.emission_rate", &ECS::ParticleEmitterComponent::emission_rate, number(0, 131072)),
            field("particles.lifetime_min", &ECS::ParticleEmitterComponent::lifetime_min, number(0.01, 60)),
            field("particles.lifetime_max", &ECS::ParticleEmitterComponent::lifetime_max, number(0.01, 60)),
            field("particles.speed_min", &ECS::ParticleEmitterComponent::speed_min, number(0, 200)),
            field("particles.speed_max", &ECS::ParticleEmitterComponent::speed_max, number(0, 200)),
            field("particles.base_size", &ECS::ParticleEmitterComponent::base_size, number(0.001, 50)),
            field("particles.spread", &ECS::ParticleEmitterComponent::spread, number(0, 180)),
            field("particles.gravity", &ECS::ParticleEmitterComponent::gravity, vectorRule(3, -100, 100)),
            field("particles.damping", &ECS::ParticleEmitterComponent::damping, number(0, 20)),
            field("particles.turbulence", &ECS::ParticleEmitterComponent::turbulence, number(0, 50)),
            field("particles.radial_acceleration", &ECS::ParticleEmitterComponent::radial_acceleration, number(-50, 50)),
            field("particles.vortex_strength", &ECS::ParticleEmitterComponent::vortex_strength, number(-50, 50)),
            field("particles.start_delay", &ECS::ParticleEmitterComponent::start_delay, number(0, 30)),
            field("particles.duration", &ECS::ParticleEmitterComponent::duration, number(0, 120)),
            field("particles.looping", &ECS::ParticleEmitterComponent::looping),
            field("particles.one_shot", &ECS::ParticleEmitterComponent::one_shot),
            field("particles.local_coords", &ECS::ParticleEmitterComponent::local_coords),
            field("particles.trail_enabled", &ECS::ParticleEmitterComponent::trail_enabled),
            field("particles.collision_enabled", &ECS::ParticleEmitterComponent::collision_enabled),
            field("particles.bounce", &ECS::ParticleEmitterComponent::bounce, number(0, 1)),
            field("particles.texture", &ECS::ParticleEmitterComponent::texture, {{"type", "string"}, {"maxBytes", 255}}),
            field("trail_renderer.enabled", &ECS::TrailRendererComponent::enabled),
            field("trail_renderer.emitting", &ECS::TrailRendererComponent::emitting),
            field("trail_renderer.lifetime", &ECS::TrailRendererComponent::lifetime, number(0.01, 30)),
            field("trail_renderer.min_vertex_distance", &ECS::TrailRendererComponent::min_vertex_distance, number(0.001, 10)),
            field("trail_renderer.width_start", &ECS::TrailRendererComponent::width_start, number(0, 20)),
            field("trail_renderer.width_end", &ECS::TrailRendererComponent::width_end, number(0, 20)),
            field("trail_renderer.local_coords", &ECS::TrailRendererComponent::local_coords),
            field("trail_renderer.texture", &ECS::TrailRendererComponent::texture, {{"type", "string"}, {"maxBytes", 255}}),
            field("animation_player.enabled", &ECS::AnimationPlayerComponent::enabled),
            field("animation_player.auto_play", &ECS::AnimationPlayerComponent::auto_play),
            field("animation_player.initial_clip", &ECS::AnimationPlayerComponent::initial_clip, {{"type", "string"}, {"maxBytes", 128}}),
            field("animation_player.apply_root_motion", &ECS::AnimationPlayerComponent::apply_root_motion),
            EditorProperty{
                "animation_player.speed", number(-10, 10),
                [](const ECS::World &w, ECS::Entity e) -> Json {
                    const auto *ap = w.getComponent<ECS::AnimationPlayerComponent>(e);
                    return ap ? Json(ap->player.speed()) : Json();
                },
                [](ECS::World &w, ECS::Entity e, const Json &v) {
                    if (auto *ap = w.getComponent<ECS::AnimationPlayerComponent>(e))
                        ap->player.setSpeed(v.get<float>());
                }
            },
            field("animation_tree.enabled", &ECS::AnimationTreeComponent::enabled),
            EditorProperty{
                "animation_tree.active", {{"type", "boolean"}},
                [](const ECS::World &w, ECS::Entity e) -> Json {
                    const auto *at = w.getComponent<ECS::AnimationTreeComponent>(e);
                    return at ? Json(at->tree.active) : Json();
                },
                [](ECS::World &w, ECS::Entity e, const Json &v) {
                    if (auto *at = w.getComponent<ECS::AnimationTreeComponent>(e))
                        at->tree.active = v.get<bool>();
                }
            },
            EditorProperty{
                "animation_tree.graph", {{"type", "string"}, {"maxBytes", 255}},
                [](const ECS::World &w, ECS::Entity e) -> Json {
                    const auto *at = w.getComponent<ECS::AnimationTreeComponent>(e);
                    return at ? Json(at->tree.graph_asset) : Json();
                },
                [](ECS::World &w, ECS::Entity e, const Json &v) {
                    if (auto *at = w.getComponent<ECS::AnimationTreeComponent>(e))
                        at->tree.graph_asset = v.get<std::string>();
                }
            },
            EditorProperty{
                "animation_tree.initial_state", {{"type", "string"}, {"maxBytes", 128}},
                [](const ECS::World &w, ECS::Entity e) -> Json {
                    const auto *at = w.getComponent<ECS::AnimationTreeComponent>(e);
                    return at ? Json(at->tree.initial_state) : Json();
                },
                [](ECS::World &w, ECS::Entity e, const Json &v) {
                    if (auto *at = w.getComponent<ECS::AnimationTreeComponent>(e))
                        at->tree.initial_state = v.get<std::string>();
                }
            },
            field("nav_mesh.enabled", &ECS::NavMeshVolumeComponent::enabled),
            field("nav_mesh.auto_bake", &ECS::NavMeshVolumeComponent::auto_bake),
            field("nav_mesh.debug_draw", &ECS::NavMeshVolumeComponent::debug_draw),
            field("nav_obstacle.enabled", &ECS::NavObstacleComponent::enabled),
            field("nav_obstacle.carve", &ECS::NavObstacleComponent::carve),
            field("nav_obstacle.half_extents", &ECS::NavObstacleComponent::half_extents, vectorRule(3, 0.05, 50)),
            field("nav_obstacle.radius", &ECS::NavObstacleComponent::radius, number(0.05, 50)),
            field("nav_obstacle.area_cost", &ECS::NavObstacleComponent::area_cost, number(0, 100)),
            field("nav_agent.enabled", &ECS::NavAgentComponent::enabled),
            field("nav_agent.max_speed", &ECS::NavAgentComponent::max_speed, number(0, 50)),
            field("nav_agent.acceleration", &ECS::NavAgentComponent::acceleration, number(0.1, 100)),
            field("nav_agent.stopping_distance", &ECS::NavAgentComponent::stopping_distance, number(0.05, 20)),
            field("nav_agent.avoidance_enabled", &ECS::NavAgentComponent::avoidance_enabled),
            field("nav_agent.avoidance_radius", &ECS::NavAgentComponent::avoidance_radius, number(0.05, 10)),
            field("nav_agent.sync_animation_speed", &ECS::NavAgentComponent::sync_animation_speed),
            field("nav_agent.debug_draw", &ECS::NavAgentComponent::debug_draw),
            field("behavior_tree.enabled", &ECS::BehaviorTreeComponent::enabled),
            field("behavior_tree.active", &ECS::BehaviorTreeComponent::active),
            field("behavior_tree.tick_interval", &ECS::BehaviorTreeComponent::tick_interval, number(0, 10)),
            field("behavior_tree.tree", &ECS::BehaviorTreeComponent::tree_asset, {{"type", "string"}, {"maxBytes", 255}}),
            field("audio_player_3d.bus", &ECS::AudioStreamPlayer3DComponent::bus, {{"type", "string"}, {"maxBytes", 64}}),
            field("audio_player_3d.volume_db", &ECS::AudioStreamPlayer3DComponent::volume_db, number(-80, 24)),
            field("audio_player_3d.pitch_scale", &ECS::AudioStreamPlayer3DComponent::pitch_scale, number(0.1, 4)),
            field("audio_player_3d.unit_size", &ECS::AudioStreamPlayer3DComponent::unit_size, number(0.1, 200)),
            field("audio_player_3d.max_distance", &ECS::AudioStreamPlayer3DComponent::max_distance, number(0, 500)),
            field("audio_player_3d.occlusion_enabled", &ECS::AudioStreamPlayer3DComponent::occlusion_enabled),
            field("audio_player_3d.occlusion_damp_db", &ECS::AudioStreamPlayer3DComponent::occlusion_damp_db, number(-48, 0)),
            field("audio_player_3d.occlusion_cutoff_hz", &ECS::AudioStreamPlayer3DComponent::occlusion_cutoff_hz, number(150, 18000)),
            field("audio_player_3d.reverb_send_scale", &ECS::AudioStreamPlayer3DComponent::reverb_send_scale, number(0, 2)),
            field("audio_player_3d.debug_draw", &ECS::AudioStreamPlayer3DComponent::debug_draw),
            field("multiplayer_sync.network_id", &ECS::MultiplayerSyncComponent::network_id, number(1, 65535, "integer")),
            field("multiplayer_sync.smooth_ms", &ECS::MultiplayerSyncComponent::smooth_ms, number(0, 500)),
            field("audio_reverb_zone.enabled", &ECS::AudioReverbZoneComponent::enabled),
            field("audio_reverb_zone.radius", &ECS::AudioReverbZoneComponent::radius, number(0.1, 200)),
            field("audio_reverb_zone.half_extents", &ECS::AudioReverbZoneComponent::half_extents, vectorRule(3, 0.1, 200)),
            field("audio_reverb_zone.blend_distance", &ECS::AudioReverbZoneComponent::blend_distance, number(0, 100)),
            field("audio_reverb_zone.reverb_bus", &ECS::AudioReverbZoneComponent::reverb_bus, {{"type", "string"}, {"maxBytes", 64}}),
            field("audio_reverb_zone.send_level", &ECS::AudioReverbZoneComponent::send_level, number(0, 1.5)),
            field("audio_reverb_zone.room_size", &ECS::AudioReverbZoneComponent::room_size, number(0, 1)),
            field("audio_reverb_zone.damping", &ECS::AudioReverbZoneComponent::damping, number(0, 1)),
            field("audio_reverb_zone.wet", &ECS::AudioReverbZoneComponent::wet, number(0, 1)),
            field("audio_reverb_zone.debug_draw", &ECS::AudioReverbZoneComponent::debug_draw),
            field("canvas.rotation", &Meta::canvas_rot_deg, number(-360, 360)),
            field("canvas.size", &Meta::canvas_size, vectorRule(2, 4, 4096)),
            field("canvas.scale", &Meta::canvas_scale, vectorRule(2, 0.05, 20)),
            field("canvas.z_index", &Meta::z_index, number(-100, 100, "integer")),
            field("canvas.color", &Meta::canvas_color, vectorRule(4, 0, 1)),
            field("canvas.text", &Meta::canvas_text, {{"type", "string"}, {"maxBytes", 255}}),
            field("canvas.font_size", &Meta::canvas_font_size, number(10, 96)),
        };
        return props;
    }

    const EditorProperty *findEditorProperty(const Engine &engine, ECS::Entity e, const std::string &path)
    {
        const auto &w = engine.world();
        const auto *m = metaOf(w, e);
        if (!m || m->hidden_internal) return nullptr;
        for (const auto &p : editorProperties())
        {
            if (path != p.path) continue;
            const auto id = path.substr(0, path.find('.'));
            if (id == "node") return &p;
            if (id == "transform" || id == "canvas")
            {
                const auto *sp = w.getComponent<ECS::SpriteAnimationComponent>(e);
                const auto *video = w.getComponent<ECS::VideoComponent>(e);
                if (id == "transform")
                    return w.hasComponent<Transform>(e) && (!isNodeKind2D(m->kind) ||
                        (sp && !sp->screen_space) || (video && !video->screen_space)) ? &p : nullptr;
                if (!isNodeKind2D(m->kind) || sp || video || w.hasComponent<ECS::TileMapComponent>(e) ||
                    w.hasComponent<ECS::Body2DComponent>(e) || w.hasComponent<ECS::Camera2DComponent>(e) ||
                    w.hasComponent<ECS::UILayoutComponent>(e) || w.hasComponent<ECS::UIWidgetComponent>(e)) return nullptr;
                if ((path == "canvas.text" || path == "canvas.font_size") && m->kind != EditorNodeKind::Label2D)
                    return nullptr;
                return &p;
            }
            const auto *desc = findComponentDescriptor(id);
            return desc && desc->has(engine, e) ? &p : nullptr;
        }
        return nullptr;
    }
}
