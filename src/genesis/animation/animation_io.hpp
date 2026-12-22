/* Versioned JSON persistence for animation resources and editor graphs. */
#ifndef __GENESIS_ANIMATION_IO_HPP__
#define __GENESIS_ANIMATION_IO_HPP__

#include "animation/animation_tree.hpp"

namespace Genesis
{
    namespace Animation
    {
        std::string clipToJson(const AnimationClip &clip, int indent = 2);
        bool clipFromJson(const std::string &text, std::shared_ptr<AnimationClip> &out, std::string *error = nullptr);
        std::string treeToJson(const AnimationTree &tree, int indent = 2);
        bool treeFromJson(const std::string &text, AnimationTree &out, std::string *error = nullptr);

        bool saveClip(const std::string &path, const AnimationClip &clip, std::string *error = nullptr);
        bool loadClip(const std::string &path, std::shared_ptr<AnimationClip> &out, std::string *error = nullptr);
        bool loadClipFromResource(const std::string &path, const std::string &asset_root,
                                  std::shared_ptr<AnimationClip> &out, std::string *error = nullptr);
        bool saveTree(const std::string &path, const AnimationTree &tree, std::string *error = nullptr);
        bool loadTree(const std::string &path, AnimationTree &out, std::string *error = nullptr);
        // Loads .animgraph.json through ResourceIO (supports filesystem paths and .gpkg virtual mounts).
        bool loadTreeFromResource(const std::string &path, const std::string &asset_root,
                                  AnimationTree &out, std::string *error = nullptr);
    }
}

#endif
