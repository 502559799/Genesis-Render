#include "demo_app.hpp"

#include "animation/ragdoll.hpp"
#include "animation/skeleton.hpp"
#include "particles/particle_system.hpp"
#include "resource/procedural_mesh.hpp"

namespace Demo
{
    void DemoApp::buildAnimation3DScene()
    {
        ECS::World &world = engine.world();
        Render::RenderScene &scene = engine.render().scene();
        buildMinimalRig();
        if (auto *controller = world.getComponent<ECS::CameraControllerComponent>(camera_))
        {
            controller->orbit_target = Math::Vec3(0.0f, 1.0f, 0.0f);
            controller->orbit_distance = 7.5f;
            controller->orbit_yaw_degrees = 24.0f;
            controller->orbit_pitch_degrees = 15.0f;
        }
        Render::RenderSettings &settings = engine.render().settings();
        settings.framegraph = true;
        settings.fg_shadows = settings.shadows_enabled = true;
        settings.fg_ssao = false;
        settings.ambient_intensity = 1.1f;

        Render::MaterialPtr ground_material = scene.createMaterial("Animation3D ground");
        ground_material->base_color = Math::Color(0.18f, 0.21f, 0.25f, 1.0f);
        ground_material->roughness = 0.9f; ground_material->metallic = 0.0f;
        ECS::Entity ground = spawnMesh("Animation3D Ground", Reflect::createMeshAsset("plane", 18.0f), ground_material, Math::Vec3(0.0f));
        world.addComponent<ECS::RigidBodyComponent>(ground, [] { ECS::RigidBodyComponent b; b.type = ECS::BodyType::Static; return b; }());
        world.addComponent<ECS::ColliderComponent>(ground, [] { ECS::ColliderComponent c; c.shape = ECS::ColliderShape::Plane; return c; }());

        const std::string model_path = asset("models/genesis_humanoid.glb");
        std::shared_ptr<ModelData> shared_model = ResourceIO::loadModel(model_path);
        anim3d_character_ = engine.spawnModel(shared_model, "Animation3D Character A", Math::Vec3(-1.35f, 0.0f, 0.0f), 1.0f);
        anim3d_second_ = engine.spawnModel(shared_model, "Animation3D Character B", Math::Vec3(1.35f, 0.0f, -0.6f), 1.0f);
        if (!anim3d_character_.valid() || !anim3d_second_.valid())
        {
            GEN_LOG_ERROR("[Demo] animation3d requires assets/models/genesis_humanoid.glb (scripts/gen_skeletal_asset.py)");
            return;
        }
        selected_ = anim3d_character_;
        addLabel(anim3d_character_, "StateMachine + Add2 + ragdoll", 2.35f, Math::Color(0.55f, 0.9f, 1.0f));
        addLabel(anim3d_second_, "Shared model / BlendSpace1D", 2.35f, Math::Color(0.8f, 0.75f, 1.0f));

        auto *player_component = world.getComponent<ECS::AnimationPlayerComponent>(anim3d_character_);
        if (player_component)
        {
            Animation::RootMotionSettings root_motion;
            root_motion.enabled = true;
            root_motion.node_index = 0;
            root_motion.extract_position = true;
            root_motion.extract_rotation = false;
            player_component->player.setRootMotion(root_motion);
            auto machine_node = std::make_shared<Animation::StateMachineNode>();
            machine_node->machine.states = {{"Idle", "Idle", 1.0f}, {"Walk", "Walk", 1.0f},
                                            {"Run", "Run", 1.0f}, {"Wave", "Wave", 1.0f}, {"Death", "Death", 1.0f}};
            machine_node->machine.transitions = {
                {"Idle", "Walk", Animation::TransitionMode::Immediate, Animation::AdvanceMode::Enabled, 0.25f, 1, true, ""},
                {"Walk", "Idle", Animation::TransitionMode::Immediate, Animation::AdvanceMode::Enabled, 0.25f, 1, true, ""},
                {"Walk", "Run", Animation::TransitionMode::Immediate, Animation::AdvanceMode::Enabled, 0.20f, 1, true, ""},
                {"Run", "Walk", Animation::TransitionMode::Immediate, Animation::AdvanceMode::Enabled, 0.20f, 1, true, ""},
                {"Idle", "Wave", Animation::TransitionMode::Immediate, Animation::AdvanceMode::Auto, 0.20f, 1, true, "wave"},
                {"Walk", "Wave", Animation::TransitionMode::Sync, Animation::AdvanceMode::Auto, 0.20f, 1, false, "wave"},
                {"Wave", "Idle", Animation::TransitionMode::AtEnd, Animation::AdvanceMode::Auto, 0.25f, 1, true, ""},
                {"*", "Death", Animation::TransitionMode::Immediate, Animation::AdvanceMode::Auto, 0.15f, 0, true, "death"},
                {"Death", "Idle", Animation::TransitionMode::AtEnd, Animation::AdvanceMode::Auto, 0.25f, 1, true, ""},
            };
            machine_node->machine.start("Idle", *player_component->library);
            auto wave = std::make_shared<Animation::ClipNode>(); wave->clip = "Wave";
            auto reference = std::make_shared<Animation::ClipNode>(); reference->clip = "Wave"; reference->speed = 0.0f;
            auto additive = std::make_shared<Animation::Add2Node>();
            additive->base = machine_node; additive->additive = wave; additive->reference = reference;
            additive->weight = animation_additive_weight_;
            auto &tree = world.addComponent<ECS::AnimationTreeComponent>(anim3d_character_);
            tree.tree.root = additive; tree.tree.setLibrary(player_component->library.get()); tree.enabled = animation_use_tree_;
        }
        auto *second_player = world.getComponent<ECS::AnimationPlayerComponent>(anim3d_second_);
        if (second_player)
        {
            second_player->player.setRootMotion({});
            auto idle = std::make_shared<Animation::ClipNode>(); idle->clip = "Idle";
            auto walk = std::make_shared<Animation::ClipNode>(); walk->clip = "Walk";
            auto run = std::make_shared<Animation::ClipNode>(); run->clip = "Run";
            auto loco = std::make_shared<Animation::BlendSpace1DNode>();
            loco->parameter = "speed";
            loco->position = 0.35f;
            loco->addPoint(0.0f, idle);
            loco->addPoint(0.5f, walk);
            loco->addPoint(1.0f, run);
            auto &tree = world.addComponent<ECS::AnimationTreeComponent>(anim3d_second_);
            tree.tree.root = loco;
            tree.tree.setParameter("speed", 0.35f);
            tree.tree.setLibrary(second_player->library.get());
        }
        if (ECS::SkeletonComponent *skeleton = world.getComponent<ECS::SkeletonComponent>(anim3d_character_))
            skeleton->show_bones = true;
        Animation::RagdollActivationSystem::configureHumanoid(world, anim3d_character_);
        animation_clip_index_ = 1; // "Idle" in the library's alphabetical list
        animation_track_index_ = animation_key_index_ = 0;
        animation_editor_status_ = "Two independent instances of one immutable glTF model";
        GEN_LOG_INFO("[Demo] animation3d: keyframes, Blend2/Add2, state machine, root motion, CPU skinning and ragdoll");
    }

    void DemoApp::buildParticleScene()
    {
        ECS::World &world = engine.world();
        Render::RenderScene &scene = engine.render().scene();
        buildMinimalRig();
        if (auto *controller = world.getComponent<ECS::CameraControllerComponent>(camera_))
        {
            controller->orbit_target = Math::Vec3(0.0f, 1.2f, 0.0f);
            controller->orbit_distance = 9.0f;
            controller->orbit_yaw_degrees = 22.0f;
            controller->orbit_pitch_degrees = 18.0f;
        }
        engine.render().settings().ambient_intensity = 1.15f;
        Render::MaterialPtr ground_material = scene.createMaterial("Particle ground");
        ground_material->base_color = Math::Color(0.12f, 0.15f, 0.19f, 1.0f); ground_material->roughness = 0.92f;
        ECS::Entity ground = spawnMesh("Particle Ground", Reflect::createMeshAsset("plane", 20.0f), ground_material, Math::Vec3(0.0f));
        world.addComponent<ECS::RigidBodyComponent>(ground, [] { ECS::RigidBodyComponent b; b.type = ECS::BodyType::Static; return b; }());
        world.addComponent<ECS::ColliderComponent>(ground, [] { ECS::ColliderComponent c; c.shape = ECS::ColliderShape::Plane; return c; }());
        Render::MaterialPtr pillar_material = scene.createMaterial("Particle occlusion pillars");
        pillar_material->base_color = Math::Color(0.32f, 0.36f, 0.42f, 1.0f); pillar_material->roughness = 0.7f;
        for (int i = 0; i < 2; ++i)
        {
            ECS::Entity pillar = spawnMesh("Particle Occluder " + std::to_string(i), Reflect::createMeshAsset("box", 1.0f),
                                           pillar_material, Math::Vec3(i ? 0.9f : -0.9f, 0.9f, i ? -0.4f : 0.3f));
            if (auto *t = world.getComponent<ECS::TransformComponent>(pillar)) t->scale = Math::Vec3(0.45f, 1.8f, 0.45f);
            world.addComponent<ECS::RigidBodyComponent>(pillar, [] { ECS::RigidBodyComponent b; b.type = ECS::BodyType::Static; return b; }());
            world.addComponent<ECS::ColliderComponent>(pillar, [] { ECS::ColliderComponent c; c.shape = ECS::ColliderShape::Box; c.half_extents = Math::Vec3(0.5f); return c; }());
        }

        auto emitter = [&](const std::string &name, const Math::Vec3 &position, const ECS::ParticleEmitterComponent &config)
        {
            ECS::Entity entity = world.createEntity(name);
            ECS::TransformComponent transform; transform.position = position;
            world.addComponent<ECS::TransformComponent>(entity, transform);
            world.addComponent<ECS::ParticleEmitterComponent>(entity, config);
            return entity;
        };
        const std::string texture = asset("textures/particle_soft.png");
        ECS::ParticleEmitterComponent fountain;
        fountain.capacity = 1400; fountain.emission_rate = 150.0f; fountain.shape = ECS::EmissionShape::Cone;
        fountain.shape_radius = 0.08f; fountain.shape_angle = 32.0f; fountain.lifetime_min = 1.6f; fountain.lifetime_max = 2.8f;
        fountain.speed_min = 2.8f; fountain.speed_max = 4.8f; fountain.gravity = Math::Vec3(0, -4.6f, 0); fountain.damping = 0.08f;
        fountain.base_size = 0.16f; fountain.texture = texture; fountain.blend_mode = ECS::BlendMode::Additive; fountain.additive = true;
        fountain.color_gradient = {{0.0f, {1.0f, 0.75f, 0.25f, 0.95f}}, {0.55f, {1.0f, 0.25f, 0.05f, 0.75f}}, {1.0f, {0.5f, 0.02f, 0.01f, 0.0f}}};
        fountain.size_curve = {{0.0f, 0.65f}, {0.25f, 1.0f}, {1.0f, 0.05f}};
        fountain.collision_enabled = true; fountain.collision_radius = 0.035f; fountain.bounce = 0.38f; fountain.friction = 0.18f;
        fountain.seed = 1337; fountain.prewarm = 0.45f;
        particle_fountain_ = emitter("Particle Fountain", Math::Vec3(-2.2f, 0.12f, 0.0f), fountain);

        ECS::ParticleEmitterComponent burst;
        burst.capacity = 128; burst.one_shot = true; burst.emission_rate = 0.0f; burst.shape = ECS::EmissionShape::SphereSurface;
        burst.shape_radius = 0.12f; burst.lifetime_min = 0.8f; burst.lifetime_max = 1.4f; burst.speed_min = 1.5f; burst.speed_max = 3.2f;
        burst.direction = Math::Vec3(0, 1, 0); burst.spread = 180.0f; burst.gravity = Math::Vec3(0, -1.8f, 0);
        burst.base_size = 0.13f; burst.texture = texture; burst.color_gradient = {{0.0f, {0.2f, 0.9f, 1.0f, 1.0f}}, {1.0f, {0.05f, 0.1f, 0.8f, 0.0f}}};
        burst.size_curve = {{0.0f, 1.0f}, {1.0f, 0.0f}}; burst.seed = 77;
        particle_burst_ = emitter("Particle One Shot", Math::Vec3(0.0f, 1.2f, -1.7f), burst);

        ECS::ParticleEmitterComponent local;
        local.capacity = 400; local.emission_rate = 65.0f; local.shape = ECS::EmissionShape::Box; local.shape_extents = Math::Vec3(0.12f);
        local.local_coords = true; local.lifetime_min = local.lifetime_max = 1.8f; local.speed_min = 0.15f; local.speed_max = 0.45f;
        local.direction = Math::Vec3(0, 1, 0); local.spread = 45.0f; local.base_size = 0.10f; local.texture = texture;
        local.color_gradient = {{0.0f, {0.85f, 0.35f, 1.0f, 0.9f}}, {1.0f, {0.2f, 0.05f, 0.6f, 0.0f}}};
        local.size_curve = {{0.0f, 1.0f}, {1.0f, 0.0f}}; local.seed = 912;
        particle_local_ = emitter("Particle Moving Local", Math::Vec3(2.0f, 1.0f, 0.0f), local);

        ECS::ParticleEmitterComponent world_emitter;
        world_emitter.capacity = 500; world_emitter.emission_rate = 80.0f; world_emitter.shape = ECS::EmissionShape::Ring;
        world_emitter.shape_radius = 0.55f; world_emitter.lifetime_min = 1.0f; world_emitter.lifetime_max = 2.0f;
        world_emitter.speed_min = 0.2f; world_emitter.speed_max = 0.7f; world_emitter.direction = Math::Vec3(0, 1, 0); world_emitter.spread = 25.0f;
        world_emitter.base_size = 0.09f; world_emitter.texture = texture; world_emitter.local_coords = false;
        world_emitter.color_gradient = {{0.0f, {0.35f, 1.0f, 0.55f, 0.85f}}, {1.0f, {0.05f, 0.25f, 0.1f, 0.0f}}};
        world_emitter.size_curve = {{0.0f, 0.5f}, {0.3f, 1.0f}, {1.0f, 0.0f}}; world_emitter.seed = 445;
        particle_world_ = emitter("Particle World Ring", Math::Vec3(0.0f, 2.5f, 1.6f), world_emitter);
        addLabel(particle_fountain_, "collision + additive", 2.5f, Math::Color(1.0f, 0.65f, 0.25f));
        addLabel(particle_local_, "local-space follower", 1.4f, Math::Color(0.8f, 0.45f, 1.0f));
        particle_selected_ = 0;
        particle_editor_status_ = "Fixed seed / fixed-step simulation; edit values then restart to replay";
        GEN_LOG_INFO("[Demo] particles: fountain, one-shot, local follower and world-space ring");
    }

    void DemoApp::updateFeatureScenes(float dt)
    {
        (void)dt;
        if (scene_ == SceneKind::Animation3D && engine.world().isAlive(anim3d_character_))
        {
            if (auto *tree_component = engine.world().getComponent<ECS::AnimationTreeComponent>(anim3d_character_))
            {
                tree_component->enabled = animation_use_tree_;
                if (auto *additive = dynamic_cast<Animation::Add2Node *>(tree_component->tree.root.get())) additive->weight = animation_additive_weight_;
            }
            const ECS::SkeletonComponent *skeleton = engine.world().getComponent<ECS::SkeletonComponent>(anim3d_character_);
            const ECS::TransformComponent *transform = engine.world().getComponent<ECS::TransformComponent>(anim3d_character_);
            if (skeleton && transform && skeleton->model)
            {
                if (skeleton->show_bones)
                    for (size_t i = 0; i < skeleton->global_poses.size(); ++i)
                    {
                        const int32_t parent = skeleton->model->nodes[i].parent;
                        if (parent < 0) continue;
                        const Math::Vec3 a = (transform->world_matrix * skeleton->global_poses[(size_t)parent]).translation();
                        const Math::Vec3 b = (transform->world_matrix * skeleton->global_poses[i]).translation();
                        engine.render().drawLine(a, b, Math::Color(1.0f, 0.75f, 0.15f, 1.0f));
                    }
                if (skeleton->show_bounds)
                    for (const auto &mesh : skeleton->skinned_meshes) engine.render().drawBox(mesh.bounds.transformed(transform->world_matrix), Math::Color(0.2f, 0.9f, 1.0f, 1.0f));
            }
        }
        if (scene_ == SceneKind::Particles)
        {
            if (auto *local = engine.world().getComponent<ECS::TransformComponent>(particle_local_))
            {
                local->position = Math::Vec3(2.0f + std::sin(time_ * 1.2f) * 0.8f, 1.0f + std::sin(time_ * 1.7f) * 0.2f, 0.0f);
                local->local_dirty = true;
            }
            if (auto *ring = engine.world().getComponent<ECS::TransformComponent>(particle_world_))
            {
                ring->rotation = Math::Quat::fromAxisAngle(Math::Vec3(0, 1, 0), time_ * 0.35f);
                ring->local_dirty = true;
            }
        }
    }
} // namespace Demo
