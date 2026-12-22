/*
 * Genesis Render - Behavior Tree, Typed Blackboard & .bt.json Persistence (P4-3)
 */
#ifndef __GENESIS_BEHAVIOR_TREE_HPP__
#define __GENESIS_BEHAVIOR_TREE_HPP__

#include "ecs/ecs.hpp"
#include "foundation_layer/math/math.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

namespace Genesis
{
    namespace Navigation
    {
        class NavigationSystem;

        enum class BTStatus : uint8_t
        {
            Idle = 0,
            Running = 1,
            Success = 2,
            Failure = 3
        };

        const char *btStatusName(BTStatus s);

        enum class BTNodeType : uint8_t
        {
            // Composites
            Sequence = 0,
            Selector,
            Parallel,
            // Decorators
            Inverter,
            Repeater,
            Cooldown,
            Timeout,
            Succeeder,
            // Conditions
            BBCheck,
            CheckTargetInRange,
            CheckArrived,
            // Actions
            Wait,
            MoveTo,
            Patrol,
            SetBB,
            AnimTrigger,
            AnimSetFloat,
            AnimSetBool,
            LuaCallback
        };

        const char *btNodeTypeName(BTNodeType type);
        bool parseBTNodeType(const std::string &name, BTNodeType &out);

        using BlackboardValue = std::variant<bool, int32_t, float, Math::Vec3, std::string>;

        class Blackboard
        {
        public:
            void set(const std::string &key, const BlackboardValue &value) { values_[key] = value; }
            void setBool(const std::string &key, bool v) { values_[key] = v; }
            void setInt(const std::string &key, int32_t v) { values_[key] = v; }
            void setFloat(const std::string &key, float v) { values_[key] = v; }
            void setVec3(const std::string &key, const Math::Vec3 &v) { values_[key] = v; }
            void setString(const std::string &key, const std::string &v) { values_[key] = v; }

            bool has(const std::string &key) const { return values_.count(key) != 0; }
            void remove(const std::string &key) { values_.erase(key); }
            void clear() { values_.clear(); }
            const BlackboardValue *find(const std::string &key) const
            {
                auto it = values_.find(key);
                return it != values_.end() ? &it->second : nullptr;
            }

            bool getBool(const std::string &key, bool fallback = false) const;
            int32_t getInt(const std::string &key, int32_t fallback = 0) const;
            float getFloat(const std::string &key, float fallback = 0.0f) const;
            Math::Vec3 getVec3(const std::string &key, const Math::Vec3 &fallback = Math::Vec3(0.0f)) const;
            std::string getString(const std::string &key, const std::string &fallback = "") const;
            const std::unordered_map<std::string, BlackboardValue> &values() const { return values_; }

        private:
            std::unordered_map<std::string, BlackboardValue> values_;
        };

        struct BTNode
        {
            uint32_t id = 0;
            BTNodeType type = BTNodeType::Sequence;
            std::string name;
            std::vector<std::shared_ptr<BTNode>> children;

            // Node configuration parameters
            std::string bb_key;
            std::string compare_op = "=="; // == != > >= < <= exists not_exists
            BlackboardValue value = 0.0f;
            std::string target_entity;
            Math::Vec3 target_pos = Math::Vec3(0.0f);
            float range = 4.0f;
            float duration = 1.0f;
            int32_t repeat_count = 0; // <= 0 infinite
            bool parallel_require_all = false;
            std::vector<Math::Vec3> waypoints;
            bool patrol_loop = true;
            std::string param_name;
            float param_float = 0.0f;
            bool param_bool = false;

            // Editor canvas layout
            Math::Vec2 editor_pos = Math::Vec2(0.0f);
            bool has_editor_pos = false;

            // Runtime execution state (visualized live in Editor)
            BTStatus last_status = BTStatus::Idle;
            float timer = 0.0f;
            float cooldown_remaining = 0.0f;
            int32_t counter = 0;
            size_t active_child = 0;
            uint64_t last_tick_frame = 0;
        };

        struct BTTickContext
        {
            ECS::World *world = nullptr;
            ECS::Entity entity = ECS::nullEntity();
            NavigationSystem *navigation = nullptr;
            float dt = 0.0f;
            uint64_t frame = 0;
            // Optional Lua callback hook: (entity, func_name, blackboard) -> BTStatus
            std::function<BTStatus(ECS::Entity, const std::string &, Blackboard &)> custom_callback;
        };

        class BehaviorTree
        {
        public:
            std::string name = "BehaviorTree";
            std::shared_ptr<BTNode> root;
            Blackboard blackboard;

            BTStatus tick(BTTickContext &ctx);
            void reset();
            bool validate(std::string *error = nullptr) const;
            void assignMissingIds();

            const std::string &activeLeafName() const { return active_leaf_name_; }
            uint32_t activeLeafId() const { return active_leaf_id_; }

        private:
            BTStatus tickNode(BTNode &node, BTTickContext &ctx);
            void resetNode(BTNode &node, bool reset_cooldown);

            std::string active_leaf_name_;
            uint32_t active_leaf_id_ = 0;
        };

        // Persistence (.bt.json, version 1, kind "Genesis.BehaviorTree")
        std::string btToJson(const BehaviorTree &tree, int indent = 2);
        bool btFromJson(const std::string &text, BehaviorTree &out, std::string *error = nullptr);
        bool saveBehaviorTree(const std::string &path, const BehaviorTree &tree, std::string *error = nullptr);
        bool loadBehaviorTreeFromResource(const std::string &path, const std::string &asset_root,
                                          BehaviorTree &out, std::string *error = nullptr);
    } // namespace Navigation
} // namespace Genesis

#endif /* __GENESIS_BEHAVIOR_TREE_HPP__ */
