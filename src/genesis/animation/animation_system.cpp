/*
 * Genesis Render - animation system implementation
 */
#include "animation/animation_system.hpp"

#include "animation/ragdoll.hpp"
#include "animation/skeleton.hpp"
#include "foundation_layer/genesis_log.hpp"
#include "reflection/engine_bindings.hpp"
#include "resource/resource_types.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Genesis
{
    namespace Animation
    {
        namespace
        {
            constexpr uint64_t kVertexFloats = 22; // interleaved Vertex (88 bytes)

            struct AnimationParams
            {
                float p0[4] = {0.0f, 0.0f, 0.0f, 0.0f}; // time, amplitude, frequency, speed
                float p1[4] = {0.0f, 0.0f, 0.0f, 0.0f}; // vertex count, ...
            };
        } // namespace

        AnimationSystem::AnimationSystem() {}
        AnimationSystem::~AnimationSystem() { shutdown(); }

        bool AnimationSystem::initialize(RHI::RHIDevice *device, Render::RenderSystem *render,
                                         API::ComputeAPI *compute)
        {
            device_ = device;
            render_ = render;
            compute_ = compute;
            return device_ != nullptr && render_ != nullptr;
        }

        bool AnimationSystem::computeAvailable() const
        {
            return compute_ && compute_->supportsHardwareCompute();
        }

        void AnimationSystem::releaseRuntime(VertexRuntime &runtime, bool destroy_output)
        {
            if (destroy_output && render_)
            {
                if (const Render::RenderSystem::EntityMeshBinding *current = render_->binding(runtime.entity))
                {
                    Render::RenderSystem::EntityMeshBinding updated = *current;
                    for (RHI::RHIBuffer *&buffer : updated.animated_vertex_buffers)
                        if (buffer == runtime.output.buffer) buffer = nullptr;
                    render_->bindEntityMeshes(updated);
                }
            }
            if (destroy_output && compute_) compute_->destroyBuffer(runtime.output);
            if (compute_) compute_->destroyBuffer(runtime.params);
            runtime.kernel.reset();
            runtime.output = API::ComputeAPI::Buffer{};
            runtime.params = API::ComputeAPI::Buffer{};
            runtime.mesh = nullptr;
            runtime.initialized = false;
        }

        void AnimationSystem::shutdown()
        {
            for (auto &kv : runtimes_) releaseRuntime(*kv.second, false);
            runtimes_.clear();
            sprite_textures_.clear();
        }

        Render::GpuTexture *AnimationSystem::spriteTexture(const std::string &path)
        {
            auto it = sprite_textures_.find(path);
            if (it != sprite_textures_.end()) return &it->second;
            if (!render_) return nullptr;
            Render::GpuTexture texture = render_->scene().textures().acquirePath(path, true);
            if (!texture.valid())
            {
                GEN_LOG_WARN("[Animation] cannot load sprite sheet '%s'", path.c_str());
                return nullptr;
            }
            auto inserted = sprite_textures_.emplace(path, texture);
            return &inserted.first->second;
        }

        void AnimationSystem::invalidateSpriteTexture(const std::string &path)
        {
            if (path.empty()) return;
            for (auto it = sprite_textures_.begin(); it != sprite_textures_.end();)
            {
                if (it->first == path || ResourceIO::samePhysicalFile(it->first, path))
                    it = sprite_textures_.erase(it);
                else
                    ++it;
            }
        }

        void AnimationSystem::updateSprite(ECS::World &world, ECS::Entity entity,
                                           ECS::SpriteAnimationComponent &sprite, float dt)
        {
            if (sprite.texture.empty()) return;
            const uint32_t frames = std::max(1u, sprite.frame_count);
            if (sprite.playing && sprite.fps > 0.0f)
            {
                sprite.time += dt;
                const float frame_time = 1.0f / sprite.fps;
                while (sprite.time >= frame_time)
                {
                    sprite.time -= frame_time;
                    if (sprite.loop) sprite.frame = (sprite.frame + 1) % frames;
                    else sprite.frame = std::min(sprite.frame + 1, frames - 1);
                }
            }
            sprite.frame = std::min(sprite.frame, frames - 1);

            Render::GpuTexture *texture = spriteTexture(sprite.texture);
            if (!texture || !texture->valid() || !render_) return;

            const uint32_t columns = std::max(1u, sprite.columns);
            const uint32_t rows = std::max(1u, sprite.rows);
            const uint32_t frame = std::min(sprite.frame, columns * rows - 1);
            const uint32_t col = frame % columns;
            const uint32_t row = frame / columns;
            const Math::Vec2 uv0((float)col / (float)columns, (float)row / (float)rows);
            const Math::Vec2 uv1((float)(col + 1) / (float)columns, (float)(row + 1) / (float)rows);

            float x = sprite.screen_position.x;
            float y = sprite.screen_position.y;
            float size = sprite.size;
            if (!sprite.screen_space)
            {
                ECS::TransformComponent *transform = world.getComponent<ECS::TransformComponent>(entity);
                if (!transform) return;
                const Render::CameraState &camera = render_->camera();
                const Math::Vec3 pos = transform->world_matrix.translation();
                const Math::Vec4 clip = camera.view_projection * Math::Vec4(pos, 1.0f);
                if (clip.w <= 1e-4f) return;
                const float ndc_x = clip.x / clip.w;
                const float ndc_y = clip.y / clip.w;
                Render::RenderTexturePtr target = render_->hdrTarget();
                const float width = target ? (float)target->width() : 1280.0f;
                const float height = target ? (float)target->height() : 720.0f;
                const float depth = Math::dot(pos - camera.position, camera.forward);
                if (depth <= camera.near_plane) return;
                const float focal = 0.5f * height / std::tan(Math::toRadians(camera.fov_degrees) * 0.5f);
                size = std::max(2.0f, sprite.size * focal / depth);
                x = (ndc_x * 0.5f + 0.5f) * width - size * 0.5f;
                y = (1.0f - (ndc_y * 0.5f + 0.5f)) * height - size * 0.5f;
            }

            render_->immediate(Render::CameraEvent::Overlay)
                .drawSprite(texture->texture, texture->sampler, x, y, size, size, uv0, uv1, sprite.tint);
            ++sprite_count_;
        }

        namespace
        {
            Reflect::Value reflectionValue(const AnimationValue &value)
            {
                if (const auto *v = std::get_if<bool>(&value)) return Reflect::Value(*v);
                if (const auto *v = std::get_if<int32_t>(&value)) return Reflect::Value((int)*v);
                if (const auto *v = std::get_if<float>(&value)) return Reflect::Value(*v);
                if (const auto *v = std::get_if<Math::Vec2>(&value)) return Reflect::Value(*v);
                if (const auto *v = std::get_if<Math::Vec3>(&value)) return Reflect::Value(*v);
                if (const auto *v = std::get_if<Math::Vec4>(&value)) return Reflect::Value(*v);
                if (const auto *v = std::get_if<Math::Quat>(&value)) return Reflect::Value(*v);
                if (const auto *v = std::get_if<Math::Color>(&value)) return Reflect::Value(*v);
                return Reflect::Value(std::get<std::string>(value));
            }

            bool splitProperty(const std::string &path, std::string &component, std::string &property)
            {
                const size_t dot = path.find('.');
                if (dot == std::string::npos || dot == 0 || dot + 1 >= path.size()) return false;
                component = path.substr(0, dot);
                property = path.substr(dot + 1);
                return true;
            }

            void applyProperty(ECS::World &world, ECS::Entity entity, const PropertyPose &property)
            {
                std::string component, name;
                if (!splitProperty(property.property, component, name)) return;
                const Reflect::ComponentBinding *binding = Reflect::findComponent(component);
                if (!binding) return;
                Reflect::Value reference = binding->get(world, entity);
                const Reflect::ObjectRef *object = reference.asObject();
                if (!object || !object->valid()) return;
                std::string error;
                if (!Reflect::setProperty(*object, name, reflectionValue(property.value), &error))
                    GEN_LOG_WARN("[Animation] property '%s': %s", property.property.c_str(), error.c_str());
            }

            void applyEvent(ECS::World &world, ECS::Entity entity, const AnimationEvent &event)
            {
                std::string component, method;
                if (!splitProperty(event.name, component, method)) return;
                const Reflect::ComponentBinding *binding = Reflect::findComponent(component);
                if (!binding) return;
                Reflect::Value reference = binding->get(world, entity);
                const Reflect::ObjectRef *object = reference.asObject();
                if (!object || !object->valid()) return;
                Reflect::Value result;
                std::string error;
                if (!Reflect::callMethod(*object, method, {reflectionValue(event.value)}, result, &error))
                    GEN_LOG_WARN("[Animation] event '%s': %s", event.name.c_str(), error.c_str());
            }
        }

        bool AnimationSystem::setupModel(ECS::World &world, ECS::Entity entity)
        {
            ECS::SkeletonComponent *skeleton = world.getComponent<ECS::SkeletonComponent>(entity);
            ECS::MeshComponent *mesh = world.getComponent<ECS::MeshComponent>(entity);
            if (!mesh || !mesh->model) return false;
            if (!skeleton && (!mesh->model->skins.empty() || !mesh->model->animations.empty()))
            {
                SkeletonSystem::initializeSkeleton(world, entity);
                skeleton = world.getComponent<ECS::SkeletonComponent>(entity);
            }
            ECS::AnimationPlayerComponent *existing = world.getComponent<ECS::AnimationPlayerComponent>(entity);
            ECS::AnimationPlayerComponent &component = existing ? *existing
                : world.addComponent<ECS::AnimationPlayerComponent>(entity);
            if (component.initialized) return true;
            if (!component.library) component.library = std::make_shared<AnimationLibrary>();
            for (const auto &clip : mesh->model->animations)
                if (!component.library->contains(clip->name))
                {
                    std::string error;
                    component.library->add(clip, &error);
                }
            component.player.setLibrary(component.library.get());
            if (skeleton)
            {
                AnimationPose rest;
                for (size_t i = 0; i < skeleton->rest_poses.size(); ++i)
                {
                    NodePose node;
                    node.position = skeleton->rest_poses[i].position;
                    node.rotation = skeleton->rest_poses[i].rotation;
                    node.scale = skeleton->rest_poses[i].scale;
                    node.mask = NodePose::PositionMask | NodePose::RotationMask | NodePose::ScaleMask;
                    if (i < skeleton->rest_morph_weights.size() && !skeleton->rest_morph_weights[i].empty())
                    {
                        node.morph_weights = skeleton->rest_morph_weights[i];
                        node.mask |= NodePose::MorphMask;
                    }
                    rest.nodes[(int32_t)i] = node;
                }
                component.player.setRestPose(rest);
            }
            if (component.initial_clip.empty() && !mesh->model->animations.empty()) component.initial_clip = mesh->model->animations.front()->name;
            if (component.auto_play && !component.initial_clip.empty()) component.player.play(component.initial_clip);
            if (ECS::AnimationTreeComponent *tree = world.getComponent<ECS::AnimationTreeComponent>(entity))
                tree->tree.setLibrary(component.library.get());
            component.initialized = true;
            return component.library->size() != 0;
        }

        AnimationPlayer *AnimationSystem::player(ECS::World &world, ECS::Entity entity)
        {
            ECS::AnimationPlayerComponent *component = world.getComponent<ECS::AnimationPlayerComponent>(entity);
            return component ? &component->player : nullptr;
        }

        AnimationTree *AnimationSystem::tree(ECS::World &world, ECS::Entity entity)
        {
            ECS::AnimationTreeComponent *component = world.getComponent<ECS::AnimationTreeComponent>(entity);
            return component ? &component->tree : nullptr;
        }

        AnimationStateMachine *AnimationSystem::stateMachine(ECS::World &world, ECS::Entity entity)
        {
            AnimationTree *animation_tree = tree(world, entity);
            if (!animation_tree || !animation_tree->root) return nullptr;
            std::function<AnimationStateMachine *(const std::shared_ptr<AnimationNode> &, int)> find =
                [&](const std::shared_ptr<AnimationNode> &node, int depth) -> AnimationStateMachine *
            {
                if (!node || depth > 16) return nullptr;
                if (auto *machine = dynamic_cast<StateMachineNode *>(node.get())) return &machine->machine;
                if (auto *blend = dynamic_cast<Blend2Node *>(node.get()))
                {
                    if (auto *found = find(blend->a, depth + 1)) return found;
                    return find(blend->b, depth + 1);
                }
                if (auto *add = dynamic_cast<Add2Node *>(node.get()))
                {
                    if (auto *found = find(add->base, depth + 1)) return found;
                    if (auto *found = find(add->additive, depth + 1)) return found;
                    return find(add->reference, depth + 1);
                }
                return nullptr;
            };
            return find(animation_tree->root, 0);
        }

        void AnimationSystem::updatePlayers(ECS::World &world, float dt)
        {
            animated_characters_ = 0;
            world.each<ECS::AnimationPlayerComponent>([&](ECS::Entity entity, ECS::AnimationPlayerComponent &component)
            {
                if (!component.enabled) return;
                if (!component.initialized) setupModel(world, entity);
                if (!component.library) return;
                component.player.setLibrary(component.library.get());
                AnimationPose pose;
                ECS::AnimationTreeComponent *tree_component = world.getComponent<ECS::AnimationTreeComponent>(entity);
                if (tree_component && tree_component->enabled && tree_component->tree.active && tree_component->tree.root)
                {
                    tree_component->tree.setLibrary(component.library.get());
                    if (AnimationStateMachine *machine = stateMachine(world, entity))
                    {
                        if (const AnimationState *state = nullptr; !machine->currentState().empty())
                        {
                            for (const auto &candidate : machine->states)
                                if (candidate.name == machine->currentState()) { state = &candidate; break; }
                            if (state && component.player.currentClip() != state->clip) component.player.play(state->clip);
                        }
                        component.player.advance(dt); // root motion/events follow the tree's active clip
                    }
                    pose = tree_component->tree.advance(dt);
                }
                else pose = component.player.advance(dt);

                ECS::SkeletonComponent *skeleton = world.getComponent<ECS::SkeletonComponent>(entity);
                if (skeleton && skeleton->initialized)
                {
                    skeleton->local_poses = skeleton->rest_poses;
                    skeleton->morph_weights = skeleton->rest_morph_weights;
                }
                const RootMotionSettings &root_settings = component.player.rootMotionSettings();
                for (const auto &entry : pose.nodes)
                {
                    const int32_t index = entry.first;
                    const NodePose &node = entry.second;
                    if (index >= 0 && skeleton && (size_t)index < skeleton->local_poses.size())
                    {
                        Math::Transform &target = skeleton->local_poses[(size_t)index];
                        if ((node.mask & NodePose::PositionMask) && !(root_settings.enabled && root_settings.extract_position && root_settings.node_index == index)) target.position = node.position;
                        if ((node.mask & NodePose::RotationMask) && !(root_settings.enabled && root_settings.extract_rotation && root_settings.node_index == index)) target.rotation = node.rotation;
                        if (node.mask & NodePose::ScaleMask) target.scale = node.scale;
                        if ((node.mask & NodePose::MorphMask) && (size_t)index < skeleton->morph_weights.size())
                            skeleton->morph_weights[(size_t)index] = node.morph_weights;
                    }
                    else if (index == -1)
                    {
                        if (ECS::TransformComponent *transform = world.getComponent<ECS::TransformComponent>(entity))
                        {
                            if (node.mask & NodePose::PositionMask) transform->position = node.position;
                            if (node.mask & NodePose::RotationMask) transform->rotation = node.rotation;
                            if (node.mask & NodePose::ScaleMask) transform->scale = node.scale;
                            transform->local_dirty = true;
                        }
                    }
                }
                for (const PropertyPose &property : pose.properties) applyProperty(world, entity, property);
                for (const AnimationEvent &event : pose.events) applyEvent(world, entity, event);

                const RootMotionDelta root_delta = component.player.consumeRootMotion();
                ECS::RagdollComponent *ragdoll = world.getComponent<ECS::RagdollComponent>(entity);
                if (component.apply_root_motion && (!ragdoll || !ragdoll->active))
                {
                    if (ECS::TransformComponent *transform = world.getComponent<ECS::TransformComponent>(entity))
                    {
                        transform->position += root_delta.position;
                        transform->rotation = (transform->rotation * root_delta.rotation).normalized();
                        transform->local_dirty = true;
                    }
                }
                ++animated_characters_;
            });
        }

        bool AnimationSystem::ensureRuntime(ECS::World &world, ECS::Entity entity, VertexRuntime &runtime)
        {
            if (runtime.initialized) return true;
            if (!compute_ || !compute_->supportsHardwareCompute() || !render_)
            {
                if (!compute_warned_)
                {
                    GEN_LOG_WARN("[Animation] compute is unavailable on this backend - vertex animation skipped");
                    compute_warned_ = true;
                }
                return false;
            }
            const Render::RenderSystem::EntityMeshBinding *binding = render_->binding(entity);
            if (!binding || binding->mesh_indices.empty())
            {
                GEN_LOG_WARN("[Animation] vertex animation entity has no renderable mesh");
                return false;
            }
            Render::GpuMesh *mesh = render_->scene().mesh(binding->mesh_indices[0]);
            if (!mesh || !mesh->vertex_buffer || mesh->vertex_count == 0) return false;

            runtime.entity = entity;
            runtime.mesh = mesh;
            runtime.output = compute_->createBuffer(
                mesh->vertex_buffer->size(),
                (uint32_t)RHI::BufferUsageFlagBits::Vertex | (uint32_t)RHI::BufferUsageFlagBits::TransferSrc |
                    (uint32_t)RHI::BufferUsageFlagBits::TransferDst,
                RHI::MemoryUsage::GpuOnly);
            runtime.params = compute_->createBuffer(sizeof(AnimationParams),
                                                    (uint32_t)RHI::BufferUsageFlagBits::Uniform,
                                                    RHI::MemoryUsage::CpuToGpu);
            if (!runtime.output.valid() || !runtime.params.valid()) return false;

            API::ComputeAPI::KernelDesc desc;
            desc.shader = "anim/vertex_anim.comp";
            desc.workgroup_x = 64;
            desc.bindings = {{0, "BaseVertexBuffer", true},
                             {1, "AnimatedVertexBuffer", false},
                             {2, "AnimParams", false}};
            std::string error;
            runtime.kernel = compute_->createKernel(desc, &error);
            if (!runtime.kernel)
            {
                GEN_LOG_ERROR("[Animation] compute kernel creation failed: %s", error.c_str());
                return false;
            }
            std::vector<API::ComputeAPI::Buffer *> buffers = {nullptr, &runtime.output, &runtime.params};
            // The base vertex buffer is not owned by the Compute API; wrap it.
            API::ComputeAPI::Buffer base;
            base.buffer = mesh->vertex_buffer;
            base.size = mesh->vertex_buffer->size();
            base.memory_usage = mesh->vertex_buffer->memoryUsage();
            buffers[0] = &base;
            if (!compute_->bind(*runtime.kernel, buffers, &error))
            {
                GEN_LOG_ERROR("[Animation] compute binding failed: %s", error.c_str());
                return false;
            }
            Render::RenderSystem::EntityMeshBinding updated = *binding;
            updated.animated_vertex_buffers.resize(updated.mesh_indices.size(), nullptr);
            updated.animated_vertex_buffers[0] = runtime.output.buffer;
            render_->bindEntityMeshes(updated);
            runtime.initialized = true;
            return true;
        }

        void AnimationSystem::updateVertex(ECS::World &world, ECS::Entity entity,
                                           ECS::VertexAnimationComponent &animation, float dt)
        {
            if (!animation.enabled) return;
            auto &slot = runtimes_[entity.id];
            if (!slot) slot = std::make_unique<VertexRuntime>();
            VertexRuntime &runtime = *slot;
            if (!ensureRuntime(world, entity, runtime)) return;
            if (!runtime.mesh || !runtime.mesh->vertex_count) return;

            AnimationParams params;
            params.p0[0] = time_;
            params.p0[1] = animation.amplitude;
            params.p0[2] = animation.frequency;
            params.p0[3] = animation.speed;
            params.p1[0] = (float)runtime.mesh->vertex_count;
            if (!compute_->write(runtime.params, &params, sizeof(params))) return;

            const uint32_t groups = (runtime.mesh->vertex_count + 63u) / 64u;
            if (RHI::RHICommandBuffer *cmd = render_->device()->currentCommandBuffer())
                compute_->dispatch(cmd, *runtime.kernel, groups, 1, 1, &runtime.output,
                                   RHI::BufferAccess::VertexAttributeRead);
            else
                compute_->execute(*runtime.kernel, groups, 1, 1, &runtime.output,
                                  RHI::BufferAccess::VertexAttributeRead);
            ++dispatch_count_;
        }

        void AnimationSystem::update(ECS::World &world, float delta_time)
        {
            if (!render_) return;
            sprite_count_ = 0;
            dispatch_count_ = 0;
            time_ += delta_time;
            updatePlayers(world, delta_time);

            world.each<ECS::SpriteAnimationComponent>([&](ECS::Entity entity, ECS::SpriteAnimationComponent &sprite)
                                                      { updateSprite(world, entity, sprite, delta_time); });
            world.each<ECS::VertexAnimationComponent>([&](ECS::Entity entity, ECS::VertexAnimationComponent &animation)
                                                      { updateVertex(world, entity, animation, delta_time); });

            // Release runtimes whose entities are gone or no longer animated.
            for (auto it = runtimes_.begin(); it != runtimes_.end();)
            {
                ECS::Entity e = it->second->entity;
                const bool alive = world.isAlive(e);
                const bool still_animated = alive && world.getComponent<ECS::VertexAnimationComponent>(e) != nullptr &&
                    world.getComponent<ECS::VertexAnimationComponent>(e)->enabled;
                if (!alive || !still_animated)
                {
                    releaseRuntime(*it->second, true);
                    it = runtimes_.erase(it);
                }
                else
                {
                    ++it;
                }
            }
        }

    } // namespace Animation
} // namespace Genesis
