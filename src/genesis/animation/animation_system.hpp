/*
 * Genesis Render - animation system
 *
 * Three animation paths share one ECS system (order 92):
 *
 *   1. SpriteAnimation  - 2D sprite-sheet sequence frames.  The system
 *                         advances time / frame and records a textured quad
 *                         with a per-frame UV rect for the screen media
 *                         layer or the transparent world pass.
 *   2. VertexAnimation  - 3D vertex animation driven by a compute shader.
 *                         A compute-written vertex buffer is bound instead of
 *                         the rest-pose buffer by the mesh pass.
 *
 *   3. Video - background decode with a single pending frame per stream.
 *
 * All paths are backend agnostic: the sprite path uses the existing
 * ui/batch pipeline, the vertex path uses the Compute API.
 */
#ifndef __GENESIS_ANIMATION_SYSTEM_HPP__
#define __GENESIS_ANIMATION_SYSTEM_HPP__

#include "api/compute_api.hpp"
#include "ecs/components.hpp"
#include "media/video_queue.hpp"
#include "renderer/render_system.hpp"

#include <array>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Genesis
{
    namespace Audio { class AudioServer; }
    namespace Animation
    {
        class AnimationSystem : public ECS::System
        {
        public:
            AnimationSystem();
            ~AnimationSystem() override;

            bool initialize(RHI::RHIDevice *device, Render::RenderSystem *render, API::ComputeAPI *compute);
            void setAudioServer(Audio::AudioServer *server) { audio_ = server; }
            void shutdown();

            const char *name() const override { return "AnimationSystem"; }
            int32_t order() const override { return 92; }
            void update(ECS::World &world, float delta_time) override;

            size_t sprites() const { return sprite_count_; }
            size_t vertex_animations() const { return runtimes_.size(); }
            size_t dispatches() const { return dispatch_count_; }
            bool computeAvailable() const;

            // Keyframe / skeletal animation runtime.  Imported clips are kept
            // in an AnimationLibrary owned by the entity component.
            bool setupModel(ECS::World &world, ECS::Entity entity);
            AnimationPlayer *player(ECS::World &world, ECS::Entity entity);
            AnimationTree *tree(ECS::World &world, ECS::Entity entity);
            AnimationStateMachine *stateMachine(ECS::World &world, ECS::Entity entity);
            size_t animatedCharacters() const { return animated_characters_; }
            // Steps skeletal players/trees explicitly for live Editor preview while game simulation is suspended.
            void stepPlayersForPreview(ECS::World &world, float dt) { updatePlayers(world, dt); }
            void invalidateVideo(const std::string &path);
            static void advanceSprite(ECS::SpriteAnimationComponent &sprite, float dt, float fps, bool loop);
            void invalidateSpriteTexture(const std::string &path);

            // Last fully submitted image; only use for the current UI frame.
            struct MediaPreview
            {
                RHI::RHITexture *texture = nullptr;
                Math::Vec2 uv0{0, 0}, uv1{1, 1};
                float aspect = 1;
            };
            bool mediaPreview(const ECS::World &world, ECS::Entity entity, MediaPreview &out, bool video) const;

            // Sorted snapshot for the canvas and visibility queries, including
            // offscreen items. Texture handles are borrowed for this frame only.
            struct ScreenItem
            {
                int32_t z;
                ECS::Entity entity;
                bool video;
                MediaPreview image;
                RHI::RHISampler *sampler;
                Math::Vec2 position;
                float width, rotation;
                Math::Color tint;
                bool operator<(const ScreenItem &b) const
                {
                    if (z != b.z) return z < b.z;
                    if (entity.id != b.entity.id) return entity.id < b.entity.id;
                    return video < b.video;
                }
            };
            const std::vector<ScreenItem> &screenItems() const { return screen_items_; }

        private:
            struct VertexRuntime
            {
                ECS::Entity entity = ECS::nullEntity();
                Render::GpuMesh *mesh = nullptr;
                API::ComputeAPI::Buffer output;
                API::ComputeAPI::Buffer params;
                std::unique_ptr<API::ComputeAPI::Kernel> kernel;
                bool initialized = false;
            };

            void updatePlayers(ECS::World &world, float dt);
            void updateSprite(ECS::Entity entity, ECS::SpriteAnimationComponent &sprite, float dt);
            void updateVideo(ECS::Entity entity, ECS::VideoComponent &video, float dt);
            void updateVertex(ECS::World &world, ECS::Entity entity, ECS::VertexAnimationComponent &animation, float dt);
            bool ensureRuntime(ECS::World &world, ECS::Entity entity, VertexRuntime &runtime);
            void releaseRuntime(VertexRuntime &runtime, bool destroy_output);
            Render::GpuTexture *spriteTexture(const std::string &path, bool screen_space);
            std::vector<ScreenItem> screen_items_;
            template <typename Component>
            bool drawMedia(ECS::Entity entity, const Component &media, RHI::RHITexture *texture,
                           RHI::RHISampler *sampler, float aspect, Math::Vec2 uv0, Math::Vec2 uv1);
            void flushScreenItems();

            struct VideoRuntime
            {
                uint64_t playback_id = 0;
                Media::VideoQueue::Handle stream;
                std::vector<RHI::RHIBuffer *> uploads;
                ECS::Entity entity;
                RHI::RHITexture *texture = nullptr;
                int width = 0, height = 0;
                std::string path, source, poster, error;
                uint32_t max_dimension = 0;
                bool started = false;
                bool ended = false;
                uint64_t voice = 0;
                std::shared_ptr<Media::VideoAudioStream> audio;
                float speed = 0, volume = 0;
                std::string bus;
            };
            Audio::AudioServer *audio_ = nullptr;
            void stopVoice(VideoRuntime &rt);
            void syncVoice(VideoRuntime &rt, const ECS::VideoComponent &video, const Media::VideoQueue::Frame &frame);
            std::vector<RHI::RHITexture *> retired_textures_;
            void retireTextures();
            std::unique_ptr<Media::VideoQueue> videos_;
            uint64_t next_playback_id_ = 0;
            VideoRuntime *videoRuntime(ECS::Entity entity, ECS::VideoComponent &video);
            void releaseVideoRuntime(VideoRuntime &runtime);
            void uploadVideoFrame(VideoRuntime &runtime, const std::vector<uint8_t> &pixels);

            struct SpriteSequenceInfo
            {
                uint32_t columns = 1;
                uint32_t rows = 1;
                uint32_t frame_count = 1;
                float fps = 12.0f;
                bool loop = true;
                bool padded = false;
                std::string atlas;
                std::vector<std::array<float, 4>> rects; // pixel rects x,y,w,h
                std::vector<double> boundaries; // cumulative seconds, N+1 entries for timed sequences
            };
            const SpriteSequenceInfo *spriteSequence(const std::string &path);

            RHI::RHIDevice *device_ = nullptr;
            Render::RenderSystem *render_ = nullptr;
            API::ComputeAPI *compute_ = nullptr;
            // The same image may be a display-space quad and a world-space material.
            std::array<std::unordered_map<std::string, Render::GpuTexture>, 2> sprite_textures_;
            std::unordered_map<std::string, SpriteSequenceInfo> sequence_cache_;
            std::unordered_set<std::string> sequence_failed_;
            std::unordered_map<uint32_t, std::unique_ptr<VideoRuntime>> video_runtimes_;
            std::unordered_map<uint32_t, std::unique_ptr<VertexRuntime>> runtimes_;
            size_t sprite_count_ = 0;
            size_t dispatch_count_ = 0;
            size_t animated_characters_ = 0;
            float time_ = 0.0f;
            bool compute_warned_ = false;
        };
    } // namespace Animation
} // namespace Genesis

#endif /* __GENESIS_ANIMATION_SYSTEM_HPP__ */
