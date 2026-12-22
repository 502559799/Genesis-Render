/* ECS-facing animation player/tree components. */
#ifndef __GENESIS_ANIMATION_COMPONENTS_HPP__
#define __GENESIS_ANIMATION_COMPONENTS_HPP__

#include "animation/animation_player.hpp"
#include "animation/animation_tree.hpp"
#include "ecs/ecs.hpp"

namespace Genesis
{
    namespace ECS
    {
        struct AnimationPlayerComponent
        {
            static constexpr const char *kComponentName = "AnimationPlayer";

            std::shared_ptr<Animation::AnimationLibrary> library;
            Animation::AnimationPlayer player;
            std::string initial_clip;
            bool auto_play = true;
            bool enabled = true;
            bool initialized = false;
            bool apply_root_motion = true;
            // Optional standalone .anim.json clip assets for generic non-skeletal node animation.
            std::vector<std::string> clip_assets;
            // Events fired during the most recent AnimationSystem tick (for Lua & Editor).
            std::vector<Animation::AnimationEvent> fired_events;
            std::vector<std::string> recent_event_log;
            uint64_t synced_clip_events_revision = 0;
        };

        struct AnimationTreeComponent
        {
            static constexpr const char *kComponentName = "AnimationTree";

            Animation::AnimationTree tree;
            bool enabled = true;
            bool apply_clip_events = true;
        };
    } // namespace ECS
} // namespace Genesis

#endif
