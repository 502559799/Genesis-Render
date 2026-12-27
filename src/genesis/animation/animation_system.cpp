/*
 * Genesis Render - animation system implementation
 */
#include "animation/animation_system.hpp"
#include <charconv>

#include "animation/ragdoll.hpp"
#include "animation/skeleton.hpp"
#include "foundation_layer/genesis_log.hpp"
#include "navigation/nav_components.hpp"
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
            for (auto &kv : video_runtimes_) releaseVideoRuntime(*kv.second);
            video_runtimes_.clear();
            videos_.reset();
            retireTextures();
            screen_items_.clear();
            audio_ = nullptr;
            sequence_failed_.clear();
            for (auto &cache : sprite_textures_) cache.clear();
            sequence_cache_.clear();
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
            if (!skeleton && mesh->model->needsPose())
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
                    rest.nodes[(int32_t)i] = node;
                    const auto &weights = skeleton->model->nodes[i].morph_weights;
                    for (size_t k = 0; k < weights.size(); ++k)
                        rest.setProperty(int32_t(i), morphProperty(k), weights[k]);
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
            return findStateMachine(animation_tree->root, 16);
        }

        void AnimationSystem::updatePlayers(ECS::World &world, float dt)
        {
            animated_characters_ = 0;
            world.each<ECS::AnimationPlayerComponent>([&](ECS::Entity entity, ECS::AnimationPlayerComponent &component)
            {
                component.fired_events.clear();
                if (!component.enabled) return;
                if (!component.initialized)
                {
                    if (!setupModel(world, entity))
                    {
                        // Standalone AnimationPlayer (non-skeletal node with custom / .anim.json clips)
                        if (!component.library) component.library = std::make_shared<AnimationLibrary>();
                        component.player.setLibrary(component.library.get());
                        if (component.initial_clip.empty() && component.library->size() > 0)
                            component.initial_clip = component.library->names().front();
                        if (component.auto_play && !component.initial_clip.empty() &&
                            component.player.currentClip().empty())
                            component.player.play(component.initial_clip);
                        if (ECS::AnimationTreeComponent *tr = world.getComponent<ECS::AnimationTreeComponent>(entity))
                            tr->tree.setLibrary(component.library.get());
                        component.initialized = true;
                    }
                }
                if (!component.library) return;
                component.player.setLibrary(component.library.get());
                ECS::AnimationTreeComponent *tree_component = world.getComponent<ECS::AnimationTreeComponent>(entity);
                // Synchronize entity-local clip_events overlays without mutating shared ModelData clips.
                if (tree_component && tree_component->apply_clip_events &&
                    component.synced_clip_events_revision != tree_component->tree.clipEventsRevision())
                {
                    const ECS::MeshComponent *mesh = world.getComponent<ECS::MeshComponent>(entity);
                    const auto &overlays = tree_component->tree.clipEvents();
                    // Reset all clips whose base exists in ModelData so removed events disappear cleanly.
                    if (mesh && mesh->model)
                    {
                        for (const auto &base_clip : mesh->model->animations)
                        {
                            if (!base_clip) continue;
                            auto it = overlays.find(base_clip->name);
                            if (it != overlays.end())
                            {
                                auto clone = std::make_shared<AnimationClip>(*base_clip);
                                clone->events.insert(clone->events.end(), it->second.begin(), it->second.end());
                                clone->sort();
                                component.library->remove(base_clip->name);
                                std::string err;
                                component.library->add(clone, &err);
                            }
                            else
                            {
                                // Restore original shared clip when overlay was cleared.
                                component.library->remove(base_clip->name);
                                std::string err;
                                component.library->add(base_clip, &err);
                            }
                        }
                    }
                    else
                    {
                        for (const auto &kv : overlays)
                        {
                            if (auto existing = component.library->find(kv.first))
                            {
                                auto clone = std::make_shared<AnimationClip>(*existing);
                                clone->events = kv.second;
                                clone->sort();
                                component.library->remove(kv.first);
                                std::string err;
                                component.library->add(clone, &err);
                            }
                        }
                    }
                    component.synced_clip_events_revision = tree_component->tree.clipEventsRevision();
                }
                AnimationPose pose;
                ECS::SkeletonComponent *skeleton = world.getComponent<ECS::SkeletonComponent>(entity);
                auto *ragdoll = world.getComponent<ECS::RagdollComponent>(entity);
                bool sample = true;
                const bool use_tree = tree_component && tree_component->enabled &&
                                      tree_component->tree.active && tree_component->tree.root;
                if (skeleton && skeleton->initialized)
                {
                    auto &sk = *skeleton;
                    uint32_t stride = 1;
                    const auto *transform = world.getComponent<ECS::TransformComponent>(entity);
                    if (sk.animation_lod && render_ && transform && !use_tree && component.player.canHoldPose() &&
                        !(ragdoll && (ragdoll->active || ragdoll->recovery_remaining > 0)))
                    {
                        // Previous completed world/camera transforms are stable before TransformSystem.
                        const float distance = Math::length(render_->camera().position - transform->world_matrix.translation());
                        const float near = std::max(.01f, sk.lod_near), far = std::max(near, sk.lod_far);
                        const float to_mid = near * (sk.lod_stride >= 2 ? .95f : 1.f);
                        const float to_far = far * (sk.lod_stride >= 4 ? .95f : 1.f);
                        stride = distance >= to_far ? 4 : distance >= to_mid ? 2 : 1;
                    }
                    if (sk.lod_stride != stride || sk.lod_generation != component.player.generation())
                        sk.lod_phase = 0;
                    sk.lod_stride = stride;
                    sk.lod_generation = component.player.generation();
                    sample = sk.lod_phase == 0;
                    sk.lod_phase = (sk.lod_phase + 1) % stride;
                }
                if (use_tree)
                {
                    tree_component->tree.setLibrary(component.library.get());
                    if (AnimationStateMachine *machine = stateMachine(world, entity))
                    {
                        if (machine->currentState().empty() && !tree_component->tree.initial_state.empty())
                            machine->start(tree_component->tree.initial_state, *component.library);
                        if (!machine->currentState().empty())
                        {
                            const AnimationState *state = nullptr;
                            for (const auto &candidate : machine->states)
                                if (candidate.name == machine->currentState()) { state = &candidate; break; }
                            if (state && !state->motion && !state->clip.empty() &&
                                component.player.currentClip() != state->clip)
                                component.player.play(state->clip);
                        }
                        if (component.player.rootMotionSettings().enabled)
                            component.player.advance(dt, false); // root motion follows active clip
                    }
                    pose = tree_component->tree.advance(dt);
                }
                else
                {
                    const auto token = component.player.generation();
                    pose = component.player.advance(dt, sample);
                    sample = sample || token != component.player.generation() || component.player.isFinished();
                }

                if (skeleton && skeleton->initialized)
                {
                    if (sample)
                    {
                        ++skeleton->sampled_frames;
                        skeleton->local_poses = skeleton->rest_poses;
                        if (skeleton->model->has_morph_targets)
                            for (auto &out : skeleton->skinned_meshes)
                                if (out.hasMorph()) out.morph_weights = skeleton->model->nodes[out.node_index].morph_weights;
                    }
                    else ++skeleton->held_frames;
                }
                const RootMotionSettings &root_settings = component.player.rootMotionSettings();
                const auto *nav_agent = world.getComponent<ECS::NavAgentComponent>(entity);
                const bool lock_root_xz = (nav_agent && nav_agent->enabled) ||
                                          (!component.apply_root_motion && root_settings.enabled);
                int32_t root_bone = -1;
                if (skeleton && skeleton->model && !skeleton->model->nodes.empty())
                {
                    for (size_t ni = 0; ni < skeleton->model->nodes.size(); ++ni)
                        if (skeleton->model->nodes[ni].parent < 0) { root_bone = (int32_t)ni; break; }
                }
                for (const auto &entry : pose.nodes)
                {
                    const int32_t index = entry.first;
                    const NodePose &node = entry.second;
                    if (index >= 0 && skeleton && (size_t)index < skeleton->local_poses.size())
                    {
                        Math::Transform &target = skeleton->local_poses[(size_t)index];
                        if ((node.mask & NodePose::PositionMask) && !(root_settings.enabled && root_settings.extract_position && root_settings.node_index == index))
                        {
                            if (lock_root_xz && index == root_bone)
                                target.position = Math::Vec3(skeleton->rest_poses[(size_t)index].position.x,
                                                             node.position.y,
                                                             skeleton->rest_poses[(size_t)index].position.z);
                            else
                                target.position = node.position;
                        }
                        if ((node.mask & NodePose::RotationMask) && !(root_settings.enabled && root_settings.extract_rotation && root_settings.node_index == index)) target.rotation = node.rotation;
                        if (node.mask & NodePose::ScaleMask) target.scale = node.scale;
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
                for (const auto &property : pose.properties)
                {
                    const auto &name = property.property;
                    if (skeleton && name.size() > 9 && name.compare(0, 8, "weights[") == 0 && name.back() == ']')
                    {
                        if (!sample) continue;
                        const auto *value = std::get_if<float>(&property.value);
                        size_t index = 0;
                        const char *end = name.data() + name.size() - 1;
                        const auto parsed = std::from_chars(name.data() + 8, end, index);
                        if (!value || !std::isfinite(*value) || parsed.ec != std::errc{} || parsed.ptr != end) continue;
                        for (auto &out : skeleton->skinned_meshes)
                            if (out.node_index == property.node_index && index < out.morph_weights.size())
                                out.morph_weights[index] = *value;
                    }
                    else applyProperty(world, entity, property);
                }
                for (const AnimationEvent &event : pose.events)
                {
                    component.fired_events.push_back(event);
                    char buf[192];
                    std::snprintf(buf, sizeof(buf), "[%.2fs] %s", event.time, event.name.c_str());
                    component.recent_event_log.emplace_back(buf);
                    if (component.recent_event_log.size() > 16u)
                        component.recent_event_log.erase(component.recent_event_log.begin());
                    if (use_tree && component.player.callbacks().custom_event)
                        component.player.callbacks().custom_event(event);
                    applyEvent(world, entity, event);
                }

                const RootMotionDelta root_delta = component.player.consumeRootMotion();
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
            retireTextures();
            screen_items_.clear();
            // Media still has to submit quads at dt=0. Evaluating animation
            // trees even at zero, however, can fire events and overwrite edits.
            if (!world.simulationSuspended()) updatePlayers(world, delta_time);

            world.each<ECS::SpriteAnimationComponent>([&](ECS::Entity entity, ECS::SpriteAnimationComponent &sprite)
                                                      { updateSprite(entity, sprite, delta_time); });
            world.each<ECS::VideoComponent>([&](ECS::Entity entity, ECS::VideoComponent &video)
                                            { updateVideo(entity, video, delta_time); });
            flushScreenItems();
            world.each<ECS::VertexAnimationComponent>([&](ECS::Entity entity, ECS::VertexAnimationComponent &animation)
                                                      { updateVertex(world, entity, animation, delta_time); });

            // Remove runtimes whose entity or Video component disappeared.
            for (auto it = video_runtimes_.begin(); it != video_runtimes_.end();)
            {
                const auto e = it->second->entity;
                auto *component = world.isAlive(e) ? world.getComponent<ECS::VideoComponent>(e) : nullptr;
                if (!component || component->path.empty() || component->path != it->second->path ||
                    component->playback_id != it->second->playback_id)
                {
                    releaseVideoRuntime(*it->second);
                    it = video_runtimes_.erase(it);
                }
                else ++it;
            }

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
