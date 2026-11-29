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
        };

        struct AnimationTreeComponent
        {
            static constexpr const char *kComponentName = "AnimationTree";

            Animation::AnimationTree tree;
            bool enabled = true;
        };
    } // namespace ECS
} // namespace Genesis

#endif
