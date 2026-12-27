/*
 * Genesis Render - Lua scripting system implementation
 */
#include "script/script_system.hpp"
#include "game/world_2d.hpp"
#include "game/ui_layout.hpp"
#include "animation/animation_io.hpp"
#include "animation/animation_system.hpp"
#include "navigation/navigation_system.hpp"
#include "navigation/behavior_tree_system.hpp"
#include "particles/vfx_asset.hpp"
#include "scene/prefab.hpp"
#include "assets/asset_pipeline.hpp"
#include "assets/memory_budget.hpp"
#include "assets/resource_closure.hpp"
#include "audio/audio_components.hpp"
#include "audio/audio_server.hpp"
#include "engine/engine.hpp"
#include "script/lua_reflection.hpp"
#include "engine/engine.hpp"
#include "reflection/engine_bindings.hpp"
#include "foundation_layer/genesis_log.hpp"
#include "resource/procedural_mesh.hpp"
#include "resource/resource_types.hpp"

#include <chrono>
#include <cmath>
#include <cstring>
#include <string>

namespace Genesis
{
    namespace Script
    {
        //==================================================================
        // Engine context exposed to the C closures
        //==================================================================
        namespace
        {
            const char *const kContextKey = "genesis.engine_context";

            struct LuaContext
            {
                ScriptSystem *self = nullptr;
                ECS::World *world = nullptr;
                Render::RenderSystem *render = nullptr;
                Platform::InputSystem *input = nullptr;
            };

            LuaContext *context(lua_State *L)
            {
                lua_getfield(L, LUA_REGISTRYINDEX, kContextKey);
                LuaContext *ctx = static_cast<LuaContext *>(lua_touserdata(L, -1));
                lua_pop(L, 1);
                return ctx;
            }

            ECS::Entity toEntity(LuaContext *ctx, lua_Integer id)
            {
                if (!ctx || !ctx->world) return ECS::nullEntity();
                if (id < 0) return ECS::nullEntity();
                return ctx->world->entityFromId((ECS::EntityId)id);
            }

            int pushError(lua_State *L, const char *msg)
            {
                // luaL_error longjmps, so this never actually returns.
                return luaL_error(L, "%s", msg);
            }

            //------------------------------------------------------------------
            // Logging
            //------------------------------------------------------------------
            int lua_log_info(lua_State *L)
            {
                const char *msg = luaL_checkstring(L, 1);
                GEN_LOG_INFO("[lua] %s", msg);
                return 0;
            }
            int lua_log_warn(lua_State *L)
            {
                const char *msg = luaL_checkstring(L, 1);
                GEN_LOG_WARN("[lua] %s", msg);
                return 0;
            }
            int lua_log_error(lua_State *L)
            {
                const char *msg = luaL_checkstring(L, 1);
                GEN_LOG_ERROR("[lua] %s", msg);
                return 0;
            }

            //------------------------------------------------------------------
            // Time
            //------------------------------------------------------------------
            int lua_elapsed(lua_State *L)
            {
                LuaContext *ctx = context(L);
                lua_pushnumber(L, ctx && ctx->self ? ctx->self->elapsed() : 0.0);
                return 1;
            }
            int lua_frame(lua_State *L)
            {
                LuaContext *ctx = context(L);
                lua_pushinteger(L, (lua_Integer)(ctx && ctx->self ? ctx->self->frameIndex() : 0));
                return 1;
            }
            int lua_set_time_scale(lua_State *L)
            {
                LuaContext *ctx = context(L);
                float s = (float)luaL_checknumber(L, 1);
                if (ctx && ctx->self) ctx->self->setTimeScale(s);
                return 0;
            }

            //------------------------------------------------------------------
            // Entities
            //------------------------------------------------------------------
            int lua_entity_create(lua_State *L)
            {
                LuaContext *ctx = context(L);
                const char *name = luaL_optstring(L, 1, "lua_entity");
                if (!ctx || !ctx->world) return pushError(L, "genesis: no world bound");
                ECS::Entity e = ctx->world->createEntity(name);
                ctx->world->addComponent<ECS::TransformComponent>(e);
                lua_pushinteger(L, (lua_Integer)e.id);
                return 1;
            }

            int lua_entity_destroy(lua_State *L)
            {
                LuaContext *ctx = context(L);
                ECS::Entity e = toEntity(ctx, luaL_checkinteger(L, 1));
                if (!ctx || !ctx->world || !ctx->world->isAlive(e)) return 0;
                ctx->world->destroyEntity(e);
                return 0;
            }

            int lua_entity_find(lua_State *L)
            {
                LuaContext *ctx = context(L);
                const char *name = luaL_checkstring(L, 1);
                if (!ctx || !ctx->world) { lua_pushnil(L); return 1; }
                for (ECS::Entity e : ctx->world->entities())
                {
                    if (ctx->world->entityName(e) == name)
                    {
                        lua_pushinteger(L, (lua_Integer)e.id);
                        return 1;
                    }
                }
                lua_pushnil(L);
                return 1;
            }

            int lua_entity_count(lua_State *L)
            {
                LuaContext *ctx = context(L);
                lua_pushinteger(L, (lua_Integer)(ctx && ctx->world ? ctx->world->entityCount() : 0));
                return 1;
            }

            int lua_entity_name(lua_State *L)
            {
                LuaContext *ctx = context(L);
                ECS::Entity e = toEntity(ctx, luaL_checkinteger(L, 1));
                if (!ctx || !ctx->world || !ctx->world->isAlive(e)) { lua_pushnil(L); return 1; }
                lua_pushstring(L, ctx->world->entityName(e).c_str());
                return 1;
            }

            //------------------------------------------------------------------
            // Transforms
            //------------------------------------------------------------------
            int lua_get_position(lua_State *L)
            {
                LuaContext *ctx = context(L);
                ECS::Entity e = toEntity(ctx, luaL_checkinteger(L, 1));
                ECS::TransformComponent *t = ctx && ctx->world ? ctx->world->getComponent<ECS::TransformComponent>(e) : nullptr;
                if (!t) return 0;
                lua_pushnumber(L, t->position.x);
                lua_pushnumber(L, t->position.y);
                lua_pushnumber(L, t->position.z);
                return 3;
            }

            int lua_set_position(lua_State *L)
            {
                LuaContext *ctx = context(L);
                ECS::Entity e = toEntity(ctx, luaL_checkinteger(L, 1));
                ECS::TransformComponent *t = ctx && ctx->world ? ctx->world->getComponent<ECS::TransformComponent>(e) : nullptr;
                if (!t) return 0;
                t->position = Math::Vec3((float)luaL_checknumber(L, 2), (float)luaL_checknumber(L, 3), (float)luaL_checknumber(L, 4));
                t->local_dirty = true;
                return 0;
            }

            int lua_translate(lua_State *L)
            {
                LuaContext *ctx = context(L);
                ECS::Entity e = toEntity(ctx, luaL_checkinteger(L, 1));
                ECS::TransformComponent *t = ctx && ctx->world ? ctx->world->getComponent<ECS::TransformComponent>(e) : nullptr;
                if (!t) return 0;
                t->position += Math::Vec3((float)luaL_checknumber(L, 2), (float)luaL_checknumber(L, 3), (float)luaL_checknumber(L, 4));
                t->local_dirty = true;
                return 0;
            }

            int lua_get_rotation(lua_State *L)
            {
                LuaContext *ctx = context(L);
                ECS::Entity e = toEntity(ctx, luaL_checkinteger(L, 1));
                ECS::TransformComponent *t = ctx && ctx->world ? ctx->world->getComponent<ECS::TransformComponent>(e) : nullptr;
                if (!t) return 0;
                Math::Vec3 euler = t->eulerAnglesDegrees();
                lua_pushnumber(L, euler.x);
                lua_pushnumber(L, euler.y);
                lua_pushnumber(L, euler.z);
                return 3;
            }

            int lua_set_rotation(lua_State *L)
            {
                LuaContext *ctx = context(L);
                ECS::Entity e = toEntity(ctx, luaL_checkinteger(L, 1));
                ECS::TransformComponent *t = ctx && ctx->world ? ctx->world->getComponent<ECS::TransformComponent>(e) : nullptr;
                if (!t) return 0;
                t->setEulerDegrees((float)luaL_checknumber(L, 2), (float)luaL_checknumber(L, 3), (float)luaL_checknumber(L, 4));
                return 0;
            }

            int lua_rotate(lua_State *L)
            {
                LuaContext *ctx = context(L);
                ECS::Entity e = toEntity(ctx, luaL_checkinteger(L, 1));
                ECS::TransformComponent *t = ctx && ctx->world ? ctx->world->getComponent<ECS::TransformComponent>(e) : nullptr;
                if (!t) return 0;
                Math::Vec3 euler = t->eulerAnglesDegrees();
                euler.x += (float)luaL_checknumber(L, 2);
                euler.y += (float)luaL_checknumber(L, 3);
                euler.z += (float)luaL_checknumber(L, 4);
                t->setEulerDegrees(euler.x, euler.y, euler.z);
                return 0;
            }

            int lua_get_scale(lua_State *L)
            {
                LuaContext *ctx = context(L);
                ECS::Entity e = toEntity(ctx, luaL_checkinteger(L, 1));
                ECS::TransformComponent *t = ctx && ctx->world ? ctx->world->getComponent<ECS::TransformComponent>(e) : nullptr;
                if (!t) return 0;
                lua_pushnumber(L, t->scale.x);
                lua_pushnumber(L, t->scale.y);
                lua_pushnumber(L, t->scale.z);
                return 3;
            }

            int lua_set_scale(lua_State *L)
            {
                LuaContext *ctx = context(L);
                ECS::Entity e = toEntity(ctx, luaL_checkinteger(L, 1));
                ECS::TransformComponent *t = ctx && ctx->world ? ctx->world->getComponent<ECS::TransformComponent>(e) : nullptr;
                if (!t) return 0;
                float v = (float)luaL_checknumber(L, 2);
                if (lua_gettop(L) >= 4)
                    t->scale = Math::Vec3(v, (float)luaL_checknumber(L, 3), (float)luaL_checknumber(L, 4));
                else
                    t->scale = Math::Vec3(v);
                t->local_dirty = true;
                return 0;
            }

            int lua_set_parent(lua_State *L)
            {
                LuaContext *ctx = context(L);
                ECS::Entity child = toEntity(ctx, luaL_checkinteger(L, 1));
                ECS::Entity parent = toEntity(ctx, luaL_checkinteger(L, 2));
                if (ctx && ctx->world) ctx->world->setParent(child, parent);
                return 0;
            }

            //------------------------------------------------------------------
            // Lights
            //------------------------------------------------------------------
            int lua_light_set(lua_State *L)
            {
                LuaContext *ctx = context(L);
                ECS::Entity e = toEntity(ctx, luaL_checkinteger(L, 1));
                ECS::LightComponent *light = ctx && ctx->world ? ctx->world->getComponent<ECS::LightComponent>(e) : nullptr;
                if (!light) return 0;
                if (lua_gettop(L) >= 2) light->intensity = (float)luaL_checknumber(L, 2);
                if (lua_gettop(L) >= 5)
                    light->color = Math::Color((float)luaL_checknumber(L, 3), (float)luaL_checknumber(L, 4),
                                               (float)luaL_checknumber(L, 5), 1.0f);
                return 0;
            }

            //------------------------------------------------------------------
            // Input
            //------------------------------------------------------------------
            SDL_Scancode scanCodeFromName(const char *name)
            {
                struct Pair { const char *n; SDL_Scancode c; };
                static const Pair table[] = {
                    {"w", SDL_SCANCODE_W}, {"a", SDL_SCANCODE_A}, {"s", SDL_SCANCODE_S}, {"d", SDL_SCANCODE_D},
                    {"q", SDL_SCANCODE_Q}, {"e", SDL_SCANCODE_E}, {"r", SDL_SCANCODE_R}, {"f", SDL_SCANCODE_F},
                    {"g", SDL_SCANCODE_G}, {"h", SDL_SCANCODE_H}, {"i", SDL_SCANCODE_I}, {"j", SDL_SCANCODE_J},
                    {"k", SDL_SCANCODE_K}, {"l", SDL_SCANCODE_L}, {"z", SDL_SCANCODE_Z}, {"x", SDL_SCANCODE_X},
                    {"c", SDL_SCANCODE_C}, {"v", SDL_SCANCODE_V}, {"b", SDL_SCANCODE_B}, {"n", SDL_SCANCODE_N},
                    {"m", SDL_SCANCODE_M}, {"p", SDL_SCANCODE_P}, {"o", SDL_SCANCODE_O}, {"u", SDL_SCANCODE_U},
                    {"y", SDL_SCANCODE_Y}, {"t", SDL_SCANCODE_T},
                    {"space", SDL_SCANCODE_SPACE}, {"lshift", SDL_SCANCODE_LSHIFT}, {"rshift", SDL_SCANCODE_RSHIFT},
                    {"shift", SDL_SCANCODE_LSHIFT}, {"lctrl", SDL_SCANCODE_LCTRL}, {"ctrl", SDL_SCANCODE_LCTRL},
                    {"alt", SDL_SCANCODE_LALT}, {"escape", SDL_SCANCODE_ESCAPE}, {"esc", SDL_SCANCODE_ESCAPE},
                    {"tab", SDL_SCANCODE_TAB}, {"enter", SDL_SCANCODE_RETURN}, {"return", SDL_SCANCODE_RETURN},
                    {"up", SDL_SCANCODE_UP}, {"down", SDL_SCANCODE_DOWN}, {"left", SDL_SCANCODE_LEFT}, {"right", SDL_SCANCODE_RIGHT},
                    {"1", SDL_SCANCODE_1}, {"2", SDL_SCANCODE_2}, {"3", SDL_SCANCODE_3}, {"4", SDL_SCANCODE_4},
                    {"5", SDL_SCANCODE_5}, {"6", SDL_SCANCODE_6}, {"7", SDL_SCANCODE_7}, {"8", SDL_SCANCODE_8},
                    {"9", SDL_SCANCODE_9}, {"0", SDL_SCANCODE_0},
                    {"f1", SDL_SCANCODE_F1}, {"f2", SDL_SCANCODE_F2}, {"f3", SDL_SCANCODE_F3}, {"f4", SDL_SCANCODE_F4},
                    {"f5", SDL_SCANCODE_F5}, {"f6", SDL_SCANCODE_F6}, {"f7", SDL_SCANCODE_F7}, {"f8", SDL_SCANCODE_F8},
                };
                for (const auto &p : table)
                    if (std::strcmp(p.n, name) == 0) return p.c;
                return SDL_SCANCODE_UNKNOWN;
            }

            template<class T>
            T *component2D(lua_State *L, int arg = 1)
            {
                auto *ctx = context(L);
                const auto entity = toEntity(ctx, luaL_checkinteger(L, arg));
                auto *c = ctx && ctx->world ? ctx->world->getComponent<T>(entity) : nullptr;
                if (!c) luaL_error(L, "entity has no %s component", T::kComponentName);
                return c;
            }

            float value2D(lua_State *L, int arg)
            {
                const auto n = luaL_checknumber(L, arg);
                if (!std::isfinite(n) || std::abs(n) > 1e7) luaL_error(L, "invalid 2D coordinate");
                return float(n);
            }

            int bodyState(lua_State *L)
            {
                auto &b = *component2D<ECS::Body2DComponent>(L);
                const auto p = b.location(), v = b.started ? b.speed : b.velocity;
                lua_pushnumber(L, p.x); lua_pushnumber(L, p.y);
                lua_pushnumber(L, v.x); lua_pushnumber(L, v.y);
                lua_pushboolean(L, b.grounded); lua_pushboolean(L, b.hit_wall); lua_pushboolean(L, b.hit_ceiling);
                return 7;
            }

            int bodyVelocity(lua_State *L)
            {
                auto &b = *component2D<ECS::Body2DComponent>(L);
                if (!b.started) b.reset();
                b.speed = {value2D(L, 2), value2D(L, 3)};
                return 0;
            }

            int bodyTeleport(lua_State *L)
            {
                auto &b = *component2D<ECS::Body2DComponent>(L);
                b.reset();
                if (!lua_isnoneornil(L, 2)) b.current = {value2D(L, 2), value2D(L, 3)};
                return 0;
            }

            int bodyOverlap(lua_State *L)
            {
                lua_pushboolean(L, Game::overlaps(*component2D<ECS::Body2DComponent>(L),
                                                *component2D<ECS::Body2DComponent>(L, 2)));
                return 1;
            }

            int tileAccess(lua_State *L)
            {
                auto &map = *component2D<ECS::TileMapComponent>(L);
                const auto x = luaL_checkinteger(L, 2), y = luaL_checkinteger(L, 3);
                const bool valid = x >= 0 && y >= 0 && x < map.columns && y < map.rows;
                if (lua_gettop(L) == 3) lua_pushinteger(L, valid ? map.tile(int(x), int(y)) : 0);
                else
                {
                    const auto id = luaL_checkinteger(L, 4);
                    lua_pushboolean(L, valid && id >= 0 && id <= UINT16_MAX && map.set(int(x), int(y), int(id)));
                }
                return 1;
            }

            int cameraUnproject(lua_State *L)
            {
                auto *ctx = context(L);
                if (!ctx || !ctx->render || !ctx->world) return pushError(L, "no 2D viewport");
                const auto view = Game::cameraView(*ctx->world, {float(ctx->render->logicalWidth()), float(ctx->render->logicalHeight())},
                                                   Game::activeCamera2D(*ctx->world));
                const auto p = view.unproject({value2D(L, 1), value2D(L, 2)});
                lua_pushnumber(L, p.x); lua_pushnumber(L, p.y);
                return 2;
            }

            ECS::Entity resolveUIArg(lua_State *L, LuaContext *ctx, int arg = 1)
            {
                if (!ctx || !ctx->world) return ECS::nullEntity();
                if (lua_type(L, arg) == LUA_TSTRING)
                    return Game::findUIEntity(*ctx->world, lua_tostring(L, arg));
                if (lua_isinteger(L, arg) || lua_isnumber(L, arg))
                    return toEntity(ctx, lua_tointeger(L, arg));
                return ECS::nullEntity();
            }

            nlohmann::json luaValueToJson(lua_State *L, int idx, int depth = 0)
            {
                if (depth > 12) return nullptr;
                const int abs_idx = lua_absindex(L, idx);
                switch (lua_type(L, abs_idx))
                {
                case LUA_TBOOLEAN: return lua_toboolean(L, abs_idx) != 0;
                case LUA_TNUMBER:
                    if (lua_isinteger(L, abs_idx)) return (int64_t)lua_tointeger(L, abs_idx);
                    return lua_tonumber(L, abs_idx);
                case LUA_TSTRING: return std::string(lua_tostring(L, abs_idx));
                case LUA_TTABLE:
                {
                    bool is_arr = true;
                    size_t count = 0;
                    lua_pushnil(L);
                    while (lua_next(L, abs_idx) != 0)
                    {
                        if (!lua_isinteger(L, -2) || lua_tointeger(L, -2) <= 0) is_arr = false;
                        ++count;
                        lua_pop(L, 1);
                    }
                    if (is_arr && count > 0)
                    {
                        nlohmann::json arr = nlohmann::json::array();
                        for (size_t i = 1; i <= count; ++i)
                        {
                            lua_rawgeti(L, abs_idx, (lua_Integer)i);
                            arr.push_back(luaValueToJson(L, -1, depth + 1));
                            lua_pop(L, 1);
                        }
                        return arr;
                    }
                    nlohmann::json obj = nlohmann::json::object();
                    lua_pushnil(L);
                    while (lua_next(L, abs_idx) != 0)
                    {
                        if (lua_type(L, -2) == LUA_TSTRING)
                            obj[lua_tostring(L, -2)] = luaValueToJson(L, -1, depth + 1);
                        lua_pop(L, 1);
                    }
                    return obj;
                }
                default: return nullptr;
                }
            }

            int uiFlag(lua_State *L, bool ECS::UIWidgetComponent::*field)
            {
                auto *ctx = context(L);
                const auto e = resolveUIArg(L, ctx, 1);
                const auto *w = ctx && ctx->world ? ctx->world->getComponent<ECS::UIWidgetComponent>(e) : nullptr;
                lua_pushboolean(L, w && (w->*field) ? 1 : 0);
                return 1;
            }

            int lua_ui_clicked(lua_State *L) { return uiFlag(L, &ECS::UIWidgetComponent::clicked); }
            int lua_ui_hovered(lua_State *L) { return uiFlag(L, &ECS::UIWidgetComponent::hovered); }
            int lua_ui_changed(lua_State *L) { return uiFlag(L, &ECS::UIWidgetComponent::changed); }
            int lua_ui_submitted(lua_State *L) { return uiFlag(L, &ECS::UIWidgetComponent::submitted); }

            int lua_ui_checked(lua_State *L)
            {
                auto *ctx = context(L);
                auto *w = ctx && ctx->world ? ctx->world->getComponent<ECS::UIWidgetComponent>(resolveUIArg(L, ctx, 1)) : nullptr;
                if (!w) { lua_pushboolean(L, 0); return 1; }
                if (!lua_isnoneornil(L, 2)) w->checked = lua_toboolean(L, 2) != 0;
                lua_pushboolean(L, w->checked ? 1 : 0);
                return 1;
            }

            int lua_ui_value(lua_State *L)
            {
                auto *ctx = context(L);
                auto *w = ctx && ctx->world ? ctx->world->getComponent<ECS::UIWidgetComponent>(resolveUIArg(L, ctx, 1)) : nullptr;
                if (!w) { lua_pushnumber(L, 0.0); return 1; }
                if (!lua_isnoneornil(L, 2))
                {
                    const float v = (float)luaL_checknumber(L, 2);
                    if (std::isfinite(v)) w->value = std::clamp(v, w->min_value, w->max_value);
                }
                lua_pushnumber(L, w->value);
                return 1;
            }

            int lua_ui_text(lua_State *L)
            {
                auto *ctx = context(L);
                auto *w = ctx && ctx->world ? ctx->world->getComponent<ECS::UIWidgetComponent>(resolveUIArg(L, ctx, 1)) : nullptr;
                if (!w) { lua_pushstring(L, ""); return 1; }
                if (!lua_isnoneornil(L, 2)) w->text = luaL_checkstring(L, 2);
                lua_pushlstring(L, w->text.data(), w->text.size());
                return 1;
            }

            int lua_ui_visible(lua_State *L)
            {
                auto *ctx = context(L);
                auto *l = ctx && ctx->world ? ctx->world->getComponent<ECS::UILayoutComponent>(resolveUIArg(L, ctx, 1)) : nullptr;
                if (!l) { lua_pushboolean(L, 0); return 1; }
                if (!lua_isnoneornil(L, 2)) l->visible = lua_toboolean(L, 2) != 0;
                lua_pushboolean(L, l->visible ? 1 : 0);
                return 1;
            }

            int lua_ui_scroll(lua_State *L)
            {
                auto *ctx = context(L);
                auto *l = ctx && ctx->world ? ctx->world->getComponent<ECS::UILayoutComponent>(resolveUIArg(L, ctx, 1)) : nullptr;
                if (!l) { lua_pushnumber(L, 0.0); lua_pushnumber(L, 0.0); return 2; }
                if (!lua_isnoneornil(L, 2))
                {
                    const float s = (float)luaL_checknumber(L, 2);
                    if (std::isfinite(s)) l->scroll_y = std::max(0.0f, s);
                }
                lua_pushnumber(L, l->scroll_y);
                lua_pushnumber(L, l->content_height);
                return 2;
            }

            int lua_ui_rect(lua_State *L)
            {
                auto *ctx = context(L);
                const auto *l = ctx && ctx->world ? ctx->world->getComponent<ECS::UILayoutComponent>(resolveUIArg(L, ctx, 1)) : nullptr;
                if (!l) { lua_pushnumber(L, 0); lua_pushnumber(L, 0); lua_pushnumber(L, 0); lua_pushnumber(L, 0); return 4; }
                lua_pushnumber(L, l->rect.x); lua_pushnumber(L, l->rect.y);
                lua_pushnumber(L, l->rect.z); lua_pushnumber(L, l->rect.w);
                return 4;
            }

            int lua_spawn_prefab(lua_State *L)
            {
                auto *ctx = context(L);
                Engine *eng = Reflect::context().engine;
                if (!ctx || !ctx->world || !eng) return pushError(L, "spawn_prefab requires an active engine");
                const std::string path = luaL_checkstring(L, 1);
                ECS::Entity parent = ECS::nullEntity();
                if (!lua_isnoneornil(L, 2)) parent = resolveUIArg(L, ctx, 2);
                const std::string name = lua_isstring(L, 3) ? lua_tostring(L, 3) : std::string();
                nlohmann::json overrides = nlohmann::json::object();
                if (lua_istable(L, 4)) overrides = luaValueToJson(L, 4);
                const std::string root = !eng->packageRoot().empty() ? eng->packageRoot() : eng->config().asset_dir;
                const auto pr = Scene::instantiatePrefabFromFile(*eng, path, root, parent, name, overrides);
                if (!pr.ok || !pr.root.valid())
                {
                    lua_pushnil(L);
                    lua_pushstring(L, pr.error.c_str());
                    return 2;
                }
                lua_pushinteger(L, (lua_Integer)pr.root.id);
                return 1;
            }

            ECS::Entity resolveEntityArg(lua_State *L, LuaContext *ctx, int idx)
            {
                if (!ctx || !ctx->world) return ECS::nullEntity();
                if (lua_isinteger(L, idx)) return ctx->world->entityFromId((ECS::EntityId)lua_tointeger(L, idx));
                if (lua_isstring(L, idx)) return ctx->world->findEntity(lua_tostring(L, idx));
                return ECS::nullEntity();
            }

            template <typename Fn>
            void forEachSubtreeEntity(ECS::World &world, ECS::Entity root, Fn &&fn)
            {
                std::vector<ECS::Entity> queue;
                queue.push_back(root);
                for (size_t i = 0; i < queue.size(); ++i)
                {
                    const ECS::Entity cur = queue[i];
                    fn(cur);
                    for (ECS::Entity cand : world.childrenOf(cur))
                    {
                        if (std::find(queue.begin(), queue.end(), cand) == queue.end())
                            queue.push_back(cand);
                    }
                }
            }

            int lua_vfx_play(lua_State *L)
            {
                auto *ctx = context(L);
                Engine *eng = Reflect::context().engine;
                const ECS::Entity e = resolveEntityArg(L, ctx, 1);
                if (!eng || !eng->hasParticles() || !e.valid()) { lua_pushboolean(L, 0); return 1; }
                forEachSubtreeEntity(*ctx->world, e, [&](ECS::Entity ent) {
                    if (auto *pe = ctx->world->getComponent<ECS::ParticleEmitterComponent>(ent))
                    {
                        pe->enabled = true;
                        if (ent == e || pe->emission_rate > 0.0f || pe->one_shot || !pe->bursts.empty())
                            pe->emitting = true;
                    }
                    if (auto *tr = ctx->world->getComponent<ECS::TrailRendererComponent>(ent))
                    {
                        tr->enabled = true;
                        tr->emitting = true;
                    }
                });
                eng->particles().restartHierarchy(*ctx->world, e);
                lua_pushboolean(L, 1);
                return 1;
            }

            int lua_vfx_stop(lua_State *L)
            {
                auto *ctx = context(L);
                const ECS::Entity e = resolveEntityArg(L, ctx, 1);
                if (!ctx || !ctx->world || !e.valid()) { lua_pushboolean(L, 0); return 1; }
                forEachSubtreeEntity(*ctx->world, e, [&](ECS::Entity ent) {
                    if (auto *pe = ctx->world->getComponent<ECS::ParticleEmitterComponent>(ent)) pe->emitting = false;
                    if (auto *tr = ctx->world->getComponent<ECS::TrailRendererComponent>(ent)) tr->emitting = false;
                });
                lua_pushboolean(L, 1);
                return 1;
            }

            int lua_vfx_restart(lua_State *L)
            {
                auto *ctx = context(L);
                Engine *eng = Reflect::context().engine;
                const ECS::Entity e = resolveEntityArg(L, ctx, 1);
                if (!eng || !eng->hasParticles() || !e.valid()) { lua_pushboolean(L, 0); return 1; }
                eng->particles().restartHierarchy(*ctx->world, e);
                lua_pushboolean(L, 1);
                return 1;
            }

            int lua_vfx_burst(lua_State *L)
            {
                auto *ctx = context(L);
                Engine *eng = Reflect::context().engine;
                const ECS::Entity e = resolveEntityArg(L, ctx, 1);
                const uint32_t count = (uint32_t)std::max<lua_Integer>(0, luaL_optinteger(L, 2, 24));
                if (!eng || !eng->hasParticles() || !e.valid()) { lua_pushinteger(L, 0); return 1; }
                const uint32_t spawned = eng->particles().burst(*ctx->world, e, count);
                lua_pushinteger(L, (lua_Integer)spawned);
                return 1;
            }

            int lua_vfx_finished(lua_State *L)
            {
                auto *ctx = context(L);
                Engine *eng = Reflect::context().engine;
                const ECS::Entity e = resolveEntityArg(L, ctx, 1);
                if (!eng || !eng->hasParticles() || !e.valid()) { lua_pushboolean(L, 0); return 1; }
                lua_pushboolean(L, eng->particles().finishedHierarchy(*ctx->world, e) ? 1 : 0);
                return 1;
            }

            int lua_vfx_preset(lua_State *L)
            {
                auto *ctx = context(L);
                Engine *eng = Reflect::context().engine;
                const ECS::Entity e = resolveEntityArg(L, ctx, 1);
                const std::string preset_name = luaL_checkstring(L, 2);
                if (!eng || !eng->hasParticles() || !e.valid()) { lua_pushboolean(L, 0); return 1; }
                auto *pe = ctx->world->getComponent<ECS::ParticleEmitterComponent>(e);
                Particles::ParticlePreset preset = Particles::ParticlePreset::Fountain;
                if (!pe || !Particles::parseParticlePreset(preset_name, preset))
                {
                    lua_pushboolean(L, 0);
                    return 1;
                }
                Particles::applyPreset(*pe, preset);
                eng->particles().restart(*ctx->world, e);
                lua_pushboolean(L, 1);
                return 1;
            }

            int lua_vfx_clear_trail(lua_State *L)
            {
                auto *ctx = context(L);
                Engine *eng = Reflect::context().engine;
                const ECS::Entity e = resolveEntityArg(L, ctx, 1);
                if (!eng || !eng->hasParticles() || !e.valid()) { lua_pushboolean(L, 0); return 1; }
                eng->particles().clearTrail(*ctx->world, e);
                lua_pushboolean(L, 1);
                return 1;
            }

            int lua_anim_play(lua_State *L)
            {
                auto *ctx = context(L);
                const ECS::Entity e = resolveEntityArg(L, ctx, 1);
                const std::string clip = luaL_checkstring(L, 2);
                const float fade = (float)luaL_optnumber(L, 3, 0.0);
                if (!ctx || !ctx->world || !e.valid()) { lua_pushboolean(L, 0); return 1; }
                auto *ap = ctx->world->getComponent<ECS::AnimationPlayerComponent>(e);
                if (!ap)
                {
                    if (Engine *eng = Reflect::context().engine; eng && eng->hasAnimation())
                    {
                        eng->animation().setupModel(*ctx->world, e);
                        ap = ctx->world->getComponent<ECS::AnimationPlayerComponent>(e);
                    }
                }
                if (!ap) { lua_pushboolean(L, 0); return 1; }
                const bool ok = fade > 0.0f ? ap->player.crossFade(clip, fade) : ap->player.play(clip);
                lua_pushboolean(L, ok ? 1 : 0);
                return 1;
            }

            int lua_anim_travel(lua_State *L)
            {
                auto *ctx = context(L);
                const ECS::Entity e = resolveEntityArg(L, ctx, 1);
                const std::string target = luaL_checkstring(L, 2);
                if (!ctx || !ctx->world || !e.valid()) { lua_pushboolean(L, 0); return 1; }
                auto *at = ctx->world->getComponent<ECS::AnimationTreeComponent>(e);
                if (!at) { lua_pushboolean(L, 0); return 1; }
                auto *sm = Animation::findStateMachine(at->tree.root);
                if (!sm) { lua_pushboolean(L, 0); return 1; }
                if (sm->currentState().empty())
                {
                    if (auto *ap = ctx->world->getComponent<ECS::AnimationPlayerComponent>(e); ap && ap->library)
                    {
                        at->tree.setLibrary(ap->library.get());
                        if (!at->tree.initial_state.empty()) sm->start(at->tree.initial_state, *ap->library);
                        else if (!sm->states.empty()) sm->start(sm->states.front().name, *ap->library);
                    }
                }
                lua_pushboolean(L, sm->travel(target) ? 1 : 0);
                return 1;
            }

            int lua_anim_state(lua_State *L)
            {
                auto *ctx = context(L);
                const ECS::Entity e = resolveEntityArg(L, ctx, 1);
                if (!ctx || !ctx->world || !e.valid())
                {
                    lua_pushstring(L, "");
                    lua_pushstring(L, "");
                    lua_pushnumber(L, 1.0);
                    return 3;
                }
                if (auto *at = ctx->world->getComponent<ECS::AnimationTreeComponent>(e))
                {
                    if (auto *sm = Animation::findStateMachine(at->tree.root))
                    {
                        lua_pushstring(L, sm->currentState().c_str());
                        lua_pushstring(L, sm->previousState().c_str());
                        lua_pushnumber(L, sm->transitionWeight());
                        return 3;
                    }
                }
                if (auto *ap = ctx->world->getComponent<ECS::AnimationPlayerComponent>(e))
                {
                    lua_pushstring(L, ap->player.currentClip().c_str());
                    lua_pushstring(L, "");
                    lua_pushnumber(L, ap->player.currentWeight());
                    return 3;
                }
                lua_pushstring(L, "");
                lua_pushstring(L, "");
                lua_pushnumber(L, 1.0);
                return 3;
            }

            int lua_anim_set_float(lua_State *L)
            {
                auto *ctx = context(L);
                const ECS::Entity e = resolveEntityArg(L, ctx, 1);
                const std::string param = luaL_checkstring(L, 2);
                const float val = (float)luaL_checknumber(L, 3);
                if (!ctx || !ctx->world || !e.valid()) { lua_pushboolean(L, 0); return 1; }
                auto *at = ctx->world->getComponent<ECS::AnimationTreeComponent>(e);
                if (!at) { lua_pushboolean(L, 0); return 1; }
                at->tree.setParameter(param, val);
                if (auto *sm = Animation::findStateMachine(at->tree.root)) sm->setFloat(param, val);
                lua_pushboolean(L, 1);
                return 1;
            }

            int lua_anim_get_float(lua_State *L)
            {
                auto *ctx = context(L);
                const ECS::Entity e = resolveEntityArg(L, ctx, 1);
                const std::string param = luaL_checkstring(L, 2);
                const float fallback = (float)luaL_optnumber(L, 3, 0.0);
                if (!ctx || !ctx->world || !e.valid()) { lua_pushnumber(L, fallback); return 1; }
                auto *at = ctx->world->getComponent<ECS::AnimationTreeComponent>(e);
                if (!at) { lua_pushnumber(L, fallback); return 1; }
                lua_pushnumber(L, at->tree.getParameter(param, fallback));
                return 1;
            }

            int lua_anim_set_bool(lua_State *L)
            {
                auto *ctx = context(L);
                const ECS::Entity e = resolveEntityArg(L, ctx, 1);
                const std::string param = luaL_checkstring(L, 2);
                const bool val = lua_toboolean(L, 3) != 0;
                if (!ctx || !ctx->world || !e.valid()) { lua_pushboolean(L, 0); return 1; }
                auto *at = ctx->world->getComponent<ECS::AnimationTreeComponent>(e);
                if (!at) { lua_pushboolean(L, 0); return 1; }
                at->tree.setBool(param, val);
                if (auto *sm = Animation::findStateMachine(at->tree.root)) sm->setCondition(param, val);
                lua_pushboolean(L, 1);
                return 1;
            }

            int lua_anim_trigger(lua_State *L)
            {
                auto *ctx = context(L);
                const ECS::Entity e = resolveEntityArg(L, ctx, 1);
                const std::string name = luaL_checkstring(L, 2);
                if (!ctx || !ctx->world || !e.valid()) { lua_pushboolean(L, 0); return 1; }
                auto *at = ctx->world->getComponent<ECS::AnimationTreeComponent>(e);
                if (!at) { lua_pushboolean(L, 0); return 1; }
                at->tree.trigger(name);
                if (auto *sm = Animation::findStateMachine(at->tree.root)) sm->trigger(name);
                lua_pushboolean(L, 1);
                return 1;
            }

            int lua_anim_event(lua_State *L)
            {
                auto *ctx = context(L);
                const ECS::Entity e = resolveEntityArg(L, ctx, 1);
                const bool has_name = !lua_isnoneornil(L, 2);
                const std::string wanted = has_name ? luaL_checkstring(L, 2) : std::string();
                if (!ctx || !ctx->world || !e.valid())
                {
                    if (has_name) lua_pushboolean(L, 0);
                    else lua_pushnil(L);
                    return 1;
                }
                auto *ap = ctx->world->getComponent<ECS::AnimationPlayerComponent>(e);
                if (!ap)
                {
                    if (has_name) lua_pushboolean(L, 0);
                    else lua_pushnil(L);
                    return 1;
                }
                if (!has_name)
                {
                    if (ap->fired_events.empty()) lua_pushnil(L);
                    else lua_pushstring(L, ap->fired_events.back().name.c_str());
                    return 1;
                }
                for (const auto &ev : ap->fired_events)
                {
                    if (ev.name == wanted)
                    {
                        lua_pushboolean(L, 1);
                        return 1;
                    }
                }
                lua_pushboolean(L, 0);
                return 1;
            }

            int lua_anim_load_graph(lua_State *L)
            {
                auto *ctx = context(L);
                Engine *eng = Reflect::context().engine;
                const ECS::Entity e = resolveEntityArg(L, ctx, 1);
                const std::string path = luaL_checkstring(L, 2);
                if (!ctx || !ctx->world || !e.valid())
                {
                    lua_pushboolean(L, 0);
                    lua_pushstring(L, "invalid entity");
                    return 2;
                }
                if (eng && eng->hasAnimation() && !ctx->world->hasComponent<ECS::AnimationPlayerComponent>(e))
                    eng->animation().setupModel(*ctx->world, e);
                auto *at = ctx->world->getComponent<ECS::AnimationTreeComponent>(e);
                if (!at) at = &ctx->world->addComponent<ECS::AnimationTreeComponent>(e);
                std::string err;
                const std::string asset_root = eng
                    ? (!eng->packageRoot().empty() ? eng->packageRoot() : eng->config().asset_dir)
                    : std::string();
                if (!Animation::loadTreeFromResource(path, asset_root, at->tree, &err))
                {
                    lua_pushboolean(L, 0);
                    lua_pushstring(L, err.c_str());
                    return 2;
                }
                at->tree.graph_asset = path;
                at->enabled = true;
                at->tree.active = true;
                if (auto *ap = ctx->world->getComponent<ECS::AnimationPlayerComponent>(e); ap && ap->library)
                {
                    at->tree.setLibrary(ap->library.get());
                    ap->synced_clip_events_revision = 0; // force re-sync clip events
                    if (auto *sm = Animation::findStateMachine(at->tree.root))
                    {
                        if (!at->tree.initial_state.empty()) sm->start(at->tree.initial_state, *ap->library);
                        else if (!sm->states.empty()) sm->start(sm->states.front().name, *ap->library);
                    }
                }
                lua_pushboolean(L, 1);
                return 1;
            }

            int lua_nav_bake(lua_State *L)
            {
                auto *ctx = context(L);
                Engine *eng = Reflect::context().engine;
                if (!ctx || !ctx->world || !eng || !eng->hasNavigation()) { lua_pushboolean(L, 0); return 1; }
                lua_pushboolean(L, eng->navigation().bakeNavMesh(*ctx->world) ? 1 : 0);
                return 1;
            }

            int lua_nav_set_target(lua_State *L)
            {
                auto *ctx = context(L);
                Engine *eng = Reflect::context().engine;
                const ECS::Entity e = resolveEntityArg(L, ctx, 1);
                if (!ctx || !ctx->world || !eng || !eng->hasNavigation() || !e.valid()) { lua_pushboolean(L, 0); return 1; }
                Math::Vec3 pos(0.0f);
                if (lua_isnumber(L, 2) && lua_isnumber(L, 3) && lua_isnumber(L, 4))
                    pos = Math::Vec3((float)lua_tonumber(L, 2), (float)lua_tonumber(L, 3), (float)lua_tonumber(L, 4));
                else
                {
                    const ECS::Entity dst = resolveEntityArg(L, ctx, 2);
                    if (dst.valid())
                        if (const auto *tc = ctx->world->getComponent<ECS::TransformComponent>(dst))
                            pos = tc->position;
                }
                lua_pushboolean(L, eng->navigation().setAgentTarget(*ctx->world, e, pos) ? 1 : 0);
                return 1;
            }

            int lua_nav_stop(lua_State *L)
            {
                auto *ctx = context(L);
                Engine *eng = Reflect::context().engine;
                const ECS::Entity e = resolveEntityArg(L, ctx, 1);
                if (!ctx || !ctx->world || !eng || !eng->hasNavigation() || !e.valid()) { lua_pushboolean(L, 0); return 1; }
                eng->navigation().stopAgent(*ctx->world, e);
                lua_pushboolean(L, 1);
                return 1;
            }

            int lua_nav_find_path(lua_State *L)
            {
                auto *ctx = context(L);
                Engine *eng = Reflect::context().engine;
                if (!ctx || !ctx->world || !eng || !eng->hasNavigation()) { lua_newtable(L); return 1; }
                const Math::Vec3 s((float)luaL_checknumber(L, 1), (float)luaL_checknumber(L, 2), (float)luaL_checknumber(L, 3));
                const Math::Vec3 g((float)luaL_checknumber(L, 4), (float)luaL_checknumber(L, 5), (float)luaL_checknumber(L, 6));
                std::vector<Math::Vec3> pts;
                bool partial = false;
                eng->navigation().findPath(*ctx->world, s, g, pts, &partial);
                lua_newtable(L);
                for (size_t i = 0; i < pts.size(); ++i)
                {
                    lua_newtable(L);
                    lua_pushnumber(L, pts[i].x); lua_setfield(L, -2, "x");
                    lua_pushnumber(L, pts[i].y); lua_setfield(L, -2, "y");
                    lua_pushnumber(L, pts[i].z); lua_setfield(L, -2, "z");
                    lua_rawseti(L, -2, (lua_Integer)(i + 1));
                }
                lua_pushboolean(L, partial ? 1 : 0);
                return 2;
            }

            int lua_nav_status(lua_State *L)
            {
                auto *ctx = context(L);
                const ECS::Entity e = resolveEntityArg(L, ctx, 1);
                if (!ctx || !ctx->world || !e.valid()) { lua_pushstring(L, "idle"); return 1; }
                const auto *a = ctx->world->getComponent<ECS::NavAgentComponent>(e);
                if (!a) { lua_pushstring(L, "idle"); return 1; }
                const char *st = "idle";
                switch (a->path_status)
                {
                    case ECS::NavPathStatus::Idle: st = "idle"; break;
                    case ECS::NavPathStatus::Moving: st = "moving"; break;
                    case ECS::NavPathStatus::Arrived: st = "arrived"; break;
                    case ECS::NavPathStatus::Partial: st = "partial"; break;
                    case ECS::NavPathStatus::Blocked: st = "blocked"; break;
                }
                lua_pushstring(L, st);
                return 1;
            }

            int lua_nav_remaining(lua_State *L)
            {
                auto *ctx = context(L);
                const ECS::Entity e = resolveEntityArg(L, ctx, 1);
                if (!ctx || !ctx->world || !e.valid()) { lua_pushnumber(L, 0.0); return 1; }
                const auto *a = ctx->world->getComponent<ECS::NavAgentComponent>(e);
                lua_pushnumber(L, a ? a->remaining_distance : 0.0f);
                return 1;
            }

            int lua_bt_load(lua_State *L)
            {
                auto *ctx = context(L);
                Engine *eng = Reflect::context().engine;
                const ECS::Entity e = resolveEntityArg(L, ctx, 1);
                const std::string path = luaL_checkstring(L, 2);
                if (!ctx || !ctx->world || !e.valid())
                {
                    lua_pushboolean(L, 0); lua_pushstring(L, "invalid entity"); return 2;
                }
                auto *bt = ctx->world->getComponent<ECS::BehaviorTreeComponent>(e);
                if (!bt) bt = &ctx->world->addComponent<ECS::BehaviorTreeComponent>(e);
                const std::string root = eng ? (!eng->packageRoot().empty() ? eng->packageRoot() : eng->config().asset_dir) : std::string();
                std::string err;
                if (!Navigation::loadBehaviorTreeFromResource(path, root, bt->tree, &err))
                {
                    lua_pushboolean(L, 0); lua_pushstring(L, err.c_str()); return 2;
                }
                bt->tree_asset = path;
                bt->enabled = true;
                bt->active = true;
                lua_pushboolean(L, 1);
                return 1;
            }

            int lua_bt_set(lua_State *L)
            {
                auto *ctx = context(L);
                const ECS::Entity e = resolveEntityArg(L, ctx, 1);
                const std::string key = luaL_checkstring(L, 2);
                if (!ctx || !ctx->world || !e.valid()) { lua_pushboolean(L, 0); return 1; }
                auto *bt = ctx->world->getComponent<ECS::BehaviorTreeComponent>(e);
                if (!bt) { lua_pushboolean(L, 0); return 1; }
                if (lua_isboolean(L, 3)) bt->tree.blackboard.setBool(key, lua_toboolean(L, 3) != 0);
                else if (lua_isnumber(L, 3) && lua_isnumber(L, 4) && lua_isnumber(L, 5))
                    bt->tree.blackboard.setVec3(key, Math::Vec3((float)lua_tonumber(L, 3), (float)lua_tonumber(L, 4), (float)lua_tonumber(L, 5)));
                else if (lua_isnumber(L, 3)) bt->tree.blackboard.setFloat(key, (float)lua_tonumber(L, 3));
                else if (lua_isstring(L, 3)) bt->tree.blackboard.setString(key, lua_tostring(L, 3));
                else if (lua_isnil(L, 3)) bt->tree.blackboard.remove(key);
                else { lua_pushboolean(L, 0); return 1; }
                lua_pushboolean(L, 1);
                return 1;
            }

            int lua_bt_get(lua_State *L)
            {
                auto *ctx = context(L);
                const ECS::Entity e = resolveEntityArg(L, ctx, 1);
                const std::string key = luaL_checkstring(L, 2);
                if (!ctx || !ctx->world || !e.valid()) { lua_pushnil(L); return 1; }
                const auto *bt = ctx->world->getComponent<ECS::BehaviorTreeComponent>(e);
                const auto *v = bt ? bt->tree.blackboard.find(key) : nullptr;
                if (!v) { lua_pushnil(L); return 1; }
                if (const auto *b = std::get_if<bool>(v)) { lua_pushboolean(L, *b ? 1 : 0); return 1; }
                if (const auto *i = std::get_if<int32_t>(v)) { lua_pushinteger(L, *i); return 1; }
                if (const auto *f = std::get_if<float>(v)) { lua_pushnumber(L, *f); return 1; }
                if (const auto *s = std::get_if<std::string>(v)) { lua_pushstring(L, s->c_str()); return 1; }
                if (const auto *p = std::get_if<Math::Vec3>(v))
                {
                    lua_pushnumber(L, p->x); lua_pushnumber(L, p->y); lua_pushnumber(L, p->z);
                    return 3;
                }
                lua_pushnil(L);
                return 1;
            }

            int lua_bt_status(lua_State *L)
            {
                auto *ctx = context(L);
                const ECS::Entity e = resolveEntityArg(L, ctx, 1);
                if (!ctx || !ctx->world || !e.valid()) { lua_pushstring(L, "Idle"); lua_pushstring(L, ""); return 2; }
                const auto *bt = ctx->world->getComponent<ECS::BehaviorTreeComponent>(e);
                if (!bt) { lua_pushstring(L, "Idle"); lua_pushstring(L, ""); return 2; }
                lua_pushstring(L, Navigation::btStatusName(bt->last_status));
                lua_pushstring(L, bt->active_node_name.c_str());
                return 2;
            }

            int lua_bt_reset(lua_State *L)
            {
                auto *ctx = context(L);
                const ECS::Entity e = resolveEntityArg(L, ctx, 1);
                if (!ctx || !ctx->world || !e.valid()) { lua_pushboolean(L, 0); return 1; }
                auto *bt = ctx->world->getComponent<ECS::BehaviorTreeComponent>(e);
                if (!bt) { lua_pushboolean(L, 0); return 1; }
                bt->tree.reset();
                bt->last_status = Navigation::BTStatus::Idle;
                bt->active_node_name.clear();
                lua_pushboolean(L, 1);
                return 1;
            }

            // ---- Audio Mixing & Spatial Audio (P4-4) --------------------
            int resolveBusArg(lua_State *L, Audio::AudioServer &as, int idx)
            {
                if (lua_isinteger(L, idx)) return (int)lua_tointeger(L, idx);
                if (lua_isstring(L, idx)) return as.getBusIndex(lua_tostring(L, idx));
                return -1;
            }

            std::string resolveAudioAssetPath(const std::string &path)
            {
                if (path.empty() || ResourceIO::fileExists(path)) return path;
                Engine *eng = Reflect::context().engine;
                if (eng)
                {
                    if (!eng->packageRoot().empty())
                    {
                        std::string p = ResourceIO::joinPath(eng->packageRoot(), path);
                        if (ResourceIO::fileExists(p)) return p;
                    }
                    if (!eng->config().asset_dir.empty())
                    {
                        std::string p = ResourceIO::joinPath(eng->config().asset_dir, path);
                        if (ResourceIO::fileExists(p)) return p;
                    }
                }
                return path;
            }

            // Session setup belongs to the application. Packages can only read
            // status and submit bounded controls to an explicitly joined host.
            int lua_net_status(lua_State *L)
            {
                const auto *eng = Reflect::context().engine;
                const Net::Status offline;
                const auto &s = eng ? eng->multiplayer().status() : offline;
                lua_createtable(L, 0, 6);
                lua_pushstring(L, Net::roleName(s.role)); lua_setfield(L, -2, "role");
                lua_pushboolean(L, s.connected); lua_setfield(L, -2, "connected");
                lua_pushnumber(L, s.age_ms); lua_setfield(L, -2, "age_ms");
                lua_pushinteger(L, s.sent); lua_setfield(L, -2, "sent");
                lua_pushinteger(L, s.received); lua_setfield(L, -2, "received");
                lua_pushinteger(L, s.rejected); lua_setfield(L, -2, "rejected");
                return 1;
            }

            int lua_net_input(lua_State *L)
            {
                Net::Input remote;
                if (auto *eng = Reflect::context().engine)
                {
                    const auto buttons = luaL_optinteger(L, 3, 0);
                    eng->multiplayer().setInput({float(luaL_optnumber(L, 1, 0)), float(luaL_optnumber(L, 2, 0)),
                                                  uint16_t(std::clamp<lua_Integer>(buttons, 0, 65535))});
                    remote = eng->multiplayer().remoteInput();
                }
                lua_pushnumber(L, remote.x);
                lua_pushnumber(L, remote.y);
                lua_pushinteger(L, remote.buttons);
                return 3;
            }

            int lua_audio_load_bus_layout(lua_State *L)
            {
                Engine *eng = Reflect::context().engine;
                if (!eng || !eng->hasAudio()) { lua_pushboolean(L, 0); return 1; }
                const std::string path = resolveAudioAssetPath(luaL_checkstring(L, 1));
                lua_pushboolean(L, eng->audio().loadBusLayoutFile(path) ? 1 : 0);
                return 1;
            }

            int lua_audio_set_bus_db(lua_State *L)
            {
                Engine *eng = Reflect::context().engine;
                if (!eng || !eng->hasAudio()) { lua_pushboolean(L, 0); return 1; }
                const int bus = resolveBusArg(L, eng->audio(), 1);
                if (bus < 0) { lua_pushboolean(L, 0); return 1; }
                eng->audio().setBusVolumeDb(bus, (float)luaL_checknumber(L, 2));
                lua_pushboolean(L, 1);
                return 1;
            }

            int lua_audio_get_bus_db(lua_State *L)
            {
                Engine *eng = Reflect::context().engine;
                if (!eng || !eng->hasAudio()) { lua_pushnumber(L, 0.0); return 1; }
                const int bus = resolveBusArg(L, eng->audio(), 1);
                lua_pushnumber(L, bus >= 0 ? eng->audio().getBusVolumeDb(bus) : 0.0);
                return 1;
            }

            int lua_audio_set_bus_mute(lua_State *L)
            {
                Engine *eng = Reflect::context().engine;
                if (!eng || !eng->hasAudio()) { lua_pushboolean(L, 0); return 1; }
                const int bus = resolveBusArg(L, eng->audio(), 1);
                if (bus < 0) { lua_pushboolean(L, 0); return 1; }
                eng->audio().setBusMute(bus, lua_toboolean(L, 2) != 0);
                lua_pushboolean(L, 1);
                return 1;
            }

            int lua_audio_set_bus_solo(lua_State *L)
            {
                Engine *eng = Reflect::context().engine;
                if (!eng || !eng->hasAudio()) { lua_pushboolean(L, 0); return 1; }
                const int bus = resolveBusArg(L, eng->audio(), 1);
                if (bus < 0) { lua_pushboolean(L, 0); return 1; }
                eng->audio().setBusSolo(bus, lua_toboolean(L, 2) != 0);
                lua_pushboolean(L, 1);
                return 1;
            }

            int lua_audio_set_bus_bypass(lua_State *L)
            {
                Engine *eng = Reflect::context().engine;
                if (!eng || !eng->hasAudio()) { lua_pushboolean(L, 0); return 1; }
                const int bus = resolveBusArg(L, eng->audio(), 1);
                if (bus < 0) { lua_pushboolean(L, 0); return 1; }
                eng->audio().setBusBypassEffects(bus, lua_toboolean(L, 2) != 0);
                lua_pushboolean(L, 1);
                return 1;
            }

            int lua_audio_set_bus_ducking(lua_State *L)
            {
                Engine *eng = Reflect::context().engine;
                if (!eng || !eng->hasAudio()) { lua_pushboolean(L, 0); return 1; }
                const int bus = resolveBusArg(L, eng->audio(), 1);
                if (bus < 0) { lua_pushboolean(L, 0); return 1; }
                Audio::BusDuckingConfig cfg = eng->audio().getBusDucking(bus);
                cfg.source_bus = lua_isstring(L, 2) ? lua_tostring(L, 2) : std::string();
                if (lua_isnumber(L, 3)) cfg.threshold_db = (float)lua_tonumber(L, 3);
                if (lua_isnumber(L, 4)) cfg.amount_db = (float)lua_tonumber(L, 4);
                if (lua_isnumber(L, 5)) cfg.attack_ms = (float)lua_tonumber(L, 5);
                if (lua_isnumber(L, 6)) cfg.release_ms = (float)lua_tonumber(L, 6);
                eng->audio().setBusDucking(bus, cfg);
                lua_pushboolean(L, 1);
                return 1;
            }

            int lua_audio_add_effect(lua_State *L)
            {
                Engine *eng = Reflect::context().engine;
                if (!eng || !eng->hasAudio()) { lua_pushinteger(L, -1); return 1; }
                const int bus = resolveBusArg(L, eng->audio(), 1);
                const std::string tname = luaL_checkstring(L, 2);
                Audio::AudioEffectType etype{};
                if (bus < 0 || !Audio::parseAudioEffectType(tname, etype)) { lua_pushinteger(L, -1); return 1; }
                lua_pushinteger(L, eng->audio().addBusEffectByType(bus, etype));
                return 1;
            }

            int lua_audio_set_effect_param(lua_State *L)
            {
                Engine *eng = Reflect::context().engine;
                if (!eng || !eng->hasAudio()) { lua_pushboolean(L, 0); return 1; }
                const int bus = resolveBusArg(L, eng->audio(), 1);
                const int fx = (int)luaL_checkinteger(L, 2);
                const std::string key = luaL_checkstring(L, 3);
                const float val = (float)luaL_checknumber(L, 4);
                lua_pushboolean(L, (bus >= 0 && eng->audio().setBusEffectParam(bus, fx, key, val)) ? 1 : 0);
                return 1;
            }

            int lua_audio_save_snapshot(lua_State *L)
            {
                Engine *eng = Reflect::context().engine;
                if (!eng || !eng->hasAudio()) { lua_pushboolean(L, 0); return 1; }
                eng->audio().saveSnapshot(luaL_checkstring(L, 1));
                lua_pushboolean(L, 1);
                return 1;
            }

            int lua_audio_apply_snapshot(lua_State *L)
            {
                Engine *eng = Reflect::context().engine;
                if (!eng || !eng->hasAudio()) { lua_pushboolean(L, 0); return 1; }
                const std::string name = luaL_checkstring(L, 1);
                const float fade = lua_isnumber(L, 2) ? (float)lua_tonumber(L, 2) : 0.0f;
                lua_pushboolean(L, eng->audio().applySnapshot(name, fade) ? 1 : 0);
                return 1;
            }

            int lua_audio_active_snapshot(lua_State *L)
            {
                Engine *eng = Reflect::context().engine;
                if (!eng || !eng->hasAudio()) { lua_pushstring(L, ""); return 1; }
                const std::string n = eng->audio().activeSnapshotName();
                lua_pushstring(L, n.c_str());
                return 1;
            }

            int lua_audio_bus_meter(lua_State *L)
            {
                Engine *eng = Reflect::context().engine;
                lua_newtable(L);
                if (!eng || !eng->hasAudio()) return 1;
                const int bus = resolveBusArg(L, eng->audio(), 1);
                const Audio::BusMeterSnapshot m = eng->audio().getBusMeter(bus);
                auto setNum = [&](const char *k, double v) { lua_pushnumber(L, v); lua_setfield(L, -2, k); };
                auto setBool = [&](const char *k, bool v) { lua_pushboolean(L, v ? 1 : 0); lua_setfield(L, -2, k); };
                setNum("peak_l", m.peak_left_db);
                setNum("peak_r", m.peak_right_db);
                setNum("rms_l", m.rms_left_db);
                setNum("rms_r", m.rms_right_db);
                setNum("duck_db", m.duck_gain_db);
                setNum("volume_db", m.volume_db);
                setBool("mute", m.mute);
                setBool("solo", m.solo);
                setBool("active", m.active);
                return 1;
            }

            int lua_audio_play_3d(lua_State *L)
            {
                Engine *eng = Reflect::context().engine;
                if (!eng || !eng->hasAudio()) { lua_pushinteger(L, 0); return 1; }
                const std::string path = resolveAudioAssetPath(luaL_checkstring(L, 1));
                const float x = (float)luaL_checknumber(L, 2);
                const float y = (float)luaL_checknumber(L, 3);
                const float z = (float)luaL_checknumber(L, 4);
                Audio::AudioStreamPtr stream = eng->audio().loadStream(path, true);
                if (!stream) { lua_pushinteger(L, 0); return 1; }
                Audio::VoiceParams vp;
                vp.spatial_mode = Audio::VoiceSpatialMode::Spatial3D;
                vp.position_3d = Math::Vec3(x, y, z);
                vp.volume_db = lua_isnumber(L, 5) ? (float)lua_tonumber(L, 5) : 0.0f;
                vp.bus = (lua_isstring(L, 6) && lua_tostring(L, 6)[0]) ? lua_tostring(L, 6) : "SFX";
                vp.pitch_scale = lua_isnumber(L, 7) ? (float)lua_tonumber(L, 7) : 1.0f;
                vp.loop = lua_isboolean(L, 8) ? (lua_toboolean(L, 8) != 0) : false;
                lua_pushinteger(L, (lua_Integer)eng->audio().play(stream, vp));
                return 1;
            }

            int lua_audio_player_info(lua_State *L)
            {
                auto *ctx = context(L);
                const ECS::Entity e = resolveEntityArg(L, ctx, 1);
                lua_newtable(L);
                if (!ctx || !ctx->world || !e.valid()) return 1;
                const auto *ap = ctx->world->getComponent<ECS::AudioStreamPlayer3DComponent>(e);
                if (!ap) return 1;
                lua_pushnumber(L, ap->current_distance); lua_setfield(L, -2, "distance");
                lua_pushnumber(L, ap->current_occlusion); lua_setfield(L, -2, "occlusion");
                lua_pushnumber(L, ap->current_reverb_send); lua_setfield(L, -2, "reverb_send");
                lua_pushstring(L, ap->active_reverb_bus.c_str()); lua_setfield(L, -2, "reverb_bus");
                lua_pushboolean(L, ap->playing ? 1 : 0); lua_setfield(L, -2, "playing");
                return 1;
            }

            int lua_spawn_vfx(lua_State *L)
            {
                auto *ctx = context(L);
                Engine *eng = Reflect::context().engine;
                if (!ctx || !ctx->world || !eng) return pushError(L, "spawn_vfx requires an active engine");
                const std::string path = luaL_checkstring(L, 1);
                ECS::Entity parent = ECS::nullEntity();
                if (!lua_isnoneornil(L, 2)) parent = resolveEntityArg(L, ctx, 2);
                const std::string name = lua_isstring(L, 3) ? lua_tostring(L, 3) : std::string();
                Math::Vec3 pos(0.0f);
                const Math::Vec3 *pos_ptr = nullptr;
                if (lua_isnumber(L, 4) && lua_isnumber(L, 5) && lua_isnumber(L, 6))
                {
                    pos = Math::Vec3((float)lua_tonumber(L, 4), (float)lua_tonumber(L, 5), (float)lua_tonumber(L, 6));
                    pos_ptr = &pos;
                }
                const std::string root = !eng->packageRoot().empty() ? eng->packageRoot() : eng->config().asset_dir;
                const auto res = Particles::instantiateVfxFromFile(*ctx->world, path, root, parent, name, pos_ptr);
                if (!res.ok || !res.root.valid())
                {
                    lua_pushnil(L);
                    lua_pushstring(L, res.error.c_str());
                    return 2;
                }
                if (eng->hasParticles()) eng->particles().restartHierarchy(*ctx->world, res.root);
                lua_pushinteger(L, (lua_Integer)res.root.id);
                return 1;
            }

            int lua_memory_budget_snapshot(lua_State *L)
            {
                Engine *eng = Reflect::context().engine;
                if (!eng) return pushError(L, "memory_budget_snapshot requires an active engine");
                const auto snap = Assets::collectEngineMemoryBudget(*eng, 16);
                lua_newtable(L);
                auto setNum = [&](const char *k, double v) { lua_pushnumber(L, v); lua_setfield(L, -2, k); };
                auto setStr = [&](const char *k, const char *v) { lua_pushstring(L, v); lua_setfield(L, -2, k); };
                setNum("cpu_used", (double)snap.cpu_total.used_bytes);
                setNum("cpu_budget", (double)snap.cpu_total.budget_bytes);
                setNum("cpu_tex_used", (double)snap.cpu_textures.used_bytes);
                setNum("cpu_model_used", (double)snap.cpu_models.used_bytes);
                setNum("cpu_audio_used", (double)snap.cpu_audio.used_bytes);
                setNum("cpu_items", (double)snap.cpu_total.item_count);
                setStr("cpu_status", Assets::budgetStatusName(snap.cpu_total.status));
                setNum("gpu_tex_used", (double)snap.gpu_textures.used_bytes);
                setNum("gpu_tex_budget", (double)snap.gpu_textures.budget_bytes);
                setNum("gpu_tex_items", (double)snap.gpu_textures.item_count);
                setNum("gpu_mesh_used", (double)snap.gpu_meshes.used_bytes);
                setNum("gpu_rt_used", (double)snap.gpu_render_targets.used_bytes);
                setNum("gpu_total_used", (double)snap.gpu_total.used_bytes);
                setNum("gpu_total_budget", (double)snap.gpu_total.budget_bytes);
                setStr("gpu_status", Assets::budgetStatusName(snap.gpu_total.status));
                setStr("overall_status", Assets::budgetStatusName(snap.overall_status));
                setNum("evicted_items", (double)(snap.cpu_total.evicted_items + snap.gpu_total.evicted_items));
                setNum("evicted_bytes", (double)(snap.cpu_total.evicted_bytes + snap.gpu_total.evicted_bytes));
                lua_pushboolean(L, snap.config.auto_evict ? 1 : 0);
                lua_setfield(L, -2, "auto_evict");
                return 1;
            }

            int lua_set_memory_budget(lua_State *L)
            {
                Engine *eng = Reflect::context().engine;
                if (!eng || !eng->hasAssets()) return pushError(L, "set_memory_budget requires an active AssetPipeline");
                auto cfg = eng->assets().memoryBudget();
                if (lua_isnumber(L, 1))
                    cfg.cpu_asset_cache_bytes = (uint64_t)std::max(0.0, lua_tonumber(L, 1)) * 1024ull * 1024ull;
                if (lua_isnumber(L, 2))
                    cfg.gpu_texture_bytes = (uint64_t)std::max(0.0, lua_tonumber(L, 2)) * 1024ull * 1024ull;
                if (lua_isnumber(L, 3))
                    cfg.total_gpu_bytes = (uint64_t)std::max(0.0, lua_tonumber(L, 3)) * 1024ull * 1024ull;
                if (lua_isboolean(L, 4))
                    cfg.auto_evict = lua_toboolean(L, 4) != 0;
                eng->assets().setMemoryBudget(cfg);
                return 0;
            }

            int lua_enforce_memory_budget(lua_State *L)
            {
                Engine *eng = Reflect::context().engine;
                if (!eng) return pushError(L, "enforce_memory_budget requires an active engine");
                const bool purge_all_cold = lua_isboolean(L, 1) && lua_toboolean(L, 1) != 0;
                const auto res = purge_all_cold ? Assets::purgeEngineColdCaches(*eng)
                                                : Assets::enforceEngineMemoryBudget(*eng);
                lua_pushinteger(L, (lua_Integer)res.evicted_items);
                lua_pushnumber(L, (double)res.evicted_bytes);
                return 2;
            }

            int lua_scene_closure_summary(lua_State *L)
            {
                Engine *eng = Reflect::context().engine;
                if (!eng) return pushError(L, "scene_closure_summary requires an active engine");
                const auto report = Assets::computeLiveSceneClosure(*eng, "live_scene");
                lua_newtable(L);
                lua_pushinteger(L, (lua_Integer)report.nodes.size()); lua_setfield(L, -2, "nodes");
                lua_pushinteger(L, (lua_Integer)report.edges.size()); lua_setfield(L, -2, "edges");
                lua_pushinteger(L, (lua_Integer)report.missing.size()); lua_setfield(L, -2, "missing");
                lua_pushinteger(L, (lua_Integer)report.cycles.size()); lua_setfield(L, -2, "cycles");
                lua_pushnumber(L, (double)report.total_disk_bytes); lua_setfield(L, -2, "disk_bytes");
                lua_pushnumber(L, (double)report.total_estimated_cpu_bytes); lua_setfield(L, -2, "est_cpu_bytes");
                lua_pushnumber(L, (double)report.total_estimated_gpu_bytes); lua_setfield(L, -2, "est_gpu_bytes");
                lua_pushboolean(L, report.complete ? 1 : 0); lua_setfield(L, -2, "complete");
                return 1;
            }

            int lua_preload_texture(lua_State *L)
            {
                Engine *eng = Reflect::context().engine;
                if (!eng) return pushError(L, "preload_texture requires an active engine");
                const std::string ref = luaL_checkstring(L, 1);
                const std::string root = !eng->packageRoot().empty() ? eng->packageRoot() : eng->config().asset_dir;
                std::string phys = ref;
                if (eng->hasAssets()) phys = eng->assets().resolvePhysicalPath(ref);
                if (!ResourceIO::fileExists(phys) && !root.empty())
                    phys = ResourceIO::joinPath(root, ref.rfind("res://", 0) == 0 ? ref.substr(6) : ref);
                if (!ResourceIO::fileExists(phys))
                {
                    lua_pushboolean(L, 0);
                    return 1;
                }
                if (eng->hasAssets())
                {
                    Assets::GtexContainer gtex;
                    eng->assets().loadGtexContainer(phys, gtex);
                }
                const auto tex = eng->render().scene().textures().acquirePath(phys, true);
                lua_pushboolean(L, tex.valid() ? 1 : 0);
                return 1;
            }

            int lua_preload_cold_stress(lua_State *L)
            {
                Engine *eng = Reflect::context().engine;
                if (!eng) return pushError(L, "preload_cold_stress requires an active engine");
                const int count = std::clamp((int)luaL_optinteger(L, 1, 3), 1, 8);
                const uint32_t dim = (uint32_t)std::clamp((int)luaL_optinteger(L, 2, 2048), 256, 2048);
                int created = 0;
                for (int i = 0; i < count; ++i)
                {
                    ImageData img;
                    img.width = dim;
                    img.height = dim;
                    img.channels = 4;
                    img.pixels.assign((size_t)dim * dim * 4, uint8_t((i * 53 + 64) & 0xFF));
                    const std::string key = "cold_stress_tex_" + std::to_string(dim) + "_" + std::to_string(i + 1);
                    const auto gt = eng->render().scene().textures().createFromImage(img, key, true, true);
                    if (gt.valid()) ++created;
                }
                lua_pushinteger(L, created);
                return 1;
            }

            int lua_preload_audio(lua_State *L)
            {
                Engine *eng = Reflect::context().engine;
                if (!eng || !eng->hasAudio())
                {
                    lua_pushboolean(L, 0);
                    return 1;
                }
                const std::string ref = luaL_checkstring(L, 1);
                const std::string root = !eng->packageRoot().empty() ? eng->packageRoot() : eng->config().asset_dir;
                std::string phys = eng->hasAssets() ? eng->assets().resolvePhysicalPath(ref) : ref;
                if (!ResourceIO::fileExists(phys) && !root.empty())
                    phys = ResourceIO::joinPath(root, ref.rfind("res://", 0) == 0 ? ref.substr(6) : ref);
                const auto stream = ResourceIO::fileExists(phys) ? eng->audio().loadStream(phys, true) : nullptr;
                lua_pushboolean(L, stream != nullptr ? 1 : 0);
                return 1;
            }

            int lua_prefab_child(lua_State *L)
            {
                auto *ctx = context(L);
                if (!ctx || !ctx->world) { lua_pushnil(L); return 1; }
                const auto root = resolveUIArg(L, ctx, 1);
                const std::string path = luaL_checkstring(L, 2);
                const auto child = Scene::findPrefabMember(*ctx->world, root, path);
                if (!child.valid()) { lua_pushnil(L); return 1; }
                lua_pushinteger(L, (lua_Integer)child.id);
                return 1;
            }

            int lua_input_key(lua_State *L)
            {
                LuaContext *ctx = context(L);
                const char *name = luaL_checkstring(L, 1);
                if (!ctx || !ctx->input) { lua_pushboolean(L, 0); return 1; }
                SDL_Scancode code = scanCodeFromName(name);
                lua_pushboolean(L, code != SDL_SCANCODE_UNKNOWN && ctx->input->keyDown(code) ? 1 : 0);
                return 1;
            }

            int lua_input_key_pressed(lua_State *L)
            {
                LuaContext *ctx = context(L);
                const char *name = luaL_checkstring(L, 1);
                if (!ctx || !ctx->input) { lua_pushboolean(L, 0); return 1; }
                SDL_Scancode code = scanCodeFromName(name);
                lua_pushboolean(L, code != SDL_SCANCODE_UNKNOWN && ctx->input->keyPressed(code) ? 1 : 0);
                return 1;
            }

            int lua_input_mouse(lua_State *L)
            {
                LuaContext *ctx = context(L);
                int button = (int)luaL_optinteger(L, 1, 0);
                lua_pushboolean(L, ctx && ctx->input && ctx->input->mouseDown(button) ? 1 : 0);
                return 1;
            }

            int lua_input_mouse_pos(lua_State *L)
            {
                LuaContext *ctx = context(L);
                Math::Vec2 p = ctx && ctx->input ? ctx->input->mousePosition() : Math::Vec2(0, 0);
                lua_pushnumber(L, p.x);
                lua_pushnumber(L, p.y);
                return 2;
            }

            int lua_input_mouse_delta(lua_State *L)
            {
                LuaContext *ctx = context(L);
                Math::Vec2 p = ctx && ctx->input ? ctx->input->mouseDelta() : Math::Vec2(0, 0);
                lua_pushnumber(L, p.x);
                lua_pushnumber(L, p.y);
                return 2;
            }

            int lua_input_wheel(lua_State *L)
            {
                LuaContext *ctx = context(L);
                lua_pushnumber(L, ctx && ctx->input ? ctx->input->wheelDelta() : 0.0);
                return 1;
            }

            //------------------------------------------------------------------
            // Render settings
            //------------------------------------------------------------------
            int lua_render_set_exposure(lua_State *L)
            {
                LuaContext *ctx = context(L);
                if (ctx && ctx->render) ctx->render->settings().exposure = (float)luaL_checknumber(L, 1);
                return 0;
            }
            int lua_render_set_gamma(lua_State *L)
            {
                LuaContext *ctx = context(L);
                if (ctx && ctx->render) ctx->render->settings().gamma = (float)luaL_checknumber(L, 1);
                return 0;
            }
            int lua_render_set_tonemap(lua_State *L)
            {
                LuaContext *ctx = context(L);
                if (ctx && ctx->render)
                    ctx->render->settings().tonemap_mode = (Render::TonemapMode)(int)luaL_checkinteger(L, 1);
                return 0;
            }
            int lua_render_set_shading(lua_State *L)
            {
                LuaContext *ctx = context(L);
                if (ctx && ctx->render)
                    ctx->render->settings().shading_mode = (Render::ShadingMode)(int)luaL_checkinteger(L, 1);
                return 0;
            }
            int lua_render_set_wireframe(lua_State *L)
            {
                LuaContext *ctx = context(L);
                if (ctx && ctx->render) ctx->render->settings().wireframe = lua_toboolean(L, 1) != 0;
                return 0;
            }
            int lua_render_set_skybox(lua_State *L)
            {
                LuaContext *ctx = context(L);
                if (ctx && ctx->render) ctx->render->settings().show_skybox = lua_toboolean(L, 1) != 0;
                return 0;
            }
            int lua_render_set_env_intensity(lua_State *L)
            {
                LuaContext *ctx = context(L);
                if (ctx && ctx->render) ctx->render->settings().env_intensity = (float)luaL_checknumber(L, 1);
                return 0;
            }
            int lua_render_set_env_rotation(lua_State *L)
            {
                LuaContext *ctx = context(L);
                if (ctx && ctx->render) ctx->render->settings().env_rotation_degrees = (float)luaL_checknumber(L, 1);
                return 0;
            }
            int lua_render_set_ambient(lua_State *L)
            {
                LuaContext *ctx = context(L);
                if (ctx && ctx->render)
                    ctx->render->settings().ambient_color = Math::Color((float)luaL_checknumber(L, 1),
                                                                        (float)luaL_checknumber(L, 2),
                                                                        (float)luaL_checknumber(L, 3));
                return 0;
            }
            int lua_render_set_ibl(lua_State *L)
            {
                LuaContext *ctx = context(L);
                if (ctx && ctx->render) ctx->render->settings().use_ibl = lua_toboolean(L, 1) != 0;
                return 0;
            }

            int lua_render_stats(lua_State *L)
            {
                LuaContext *ctx = context(L);
                lua_newtable(L);
                if (!ctx || !ctx->render) return 1;
                const Render::RenderStats &s = ctx->render->stats();
                lua_pushinteger(L, s.draw_calls); lua_setfield(L, -2, "draw_calls");
                lua_pushinteger(L, s.triangles); lua_setfield(L, -2, "triangles");
                lua_pushinteger(L, s.opaque_items); lua_setfield(L, -2, "opaque_items");
                lua_pushinteger(L, s.transparent_items); lua_setfield(L, -2, "transparent_items");
                lua_pushinteger(L, s.culled_items); lua_setfield(L, -2, "culled_items");
                lua_pushinteger(L, s.active_lights); lua_setfield(L, -2, "lights");
                lua_pushinteger(L, s.meshes); lua_setfield(L, -2, "meshes");
                lua_pushinteger(L, s.materials); lua_setfield(L, -2, "materials");
                lua_pushnumber(L, s.scene_ms); lua_setfield(L, -2, "scene_ms");
                lua_pushnumber(L, s.present_ms); lua_setfield(L, -2, "present_ms");
                lua_pushinteger(L, (lua_Integer)s.frame_index); lua_setfield(L, -2, "frame");
                lua_pushboolean(L, ctx->render->iblReady() ? 1 : 0); lua_setfield(L, -2, "ibl_ready");
                lua_pushstring(L, RHI::backendTypeName(ctx->render->device()->backend())); lua_setfield(L, -2, "backend");
                return 1;
            }

            int lua_render_draw_line(lua_State *L)
            {
                LuaContext *ctx = context(L);
                if (!ctx || !ctx->render) return 0;
                Math::Vec3 a((float)luaL_checknumber(L, 1), (float)luaL_checknumber(L, 2), (float)luaL_checknumber(L, 3));
                Math::Vec3 b((float)luaL_checknumber(L, 4), (float)luaL_checknumber(L, 5), (float)luaL_checknumber(L, 6));
                Math::Color c(1, 1, 1, 1);
                if (lua_gettop(L) >= 9)
                    c = Math::Color((float)luaL_checknumber(L, 7), (float)luaL_checknumber(L, 8), (float)luaL_checknumber(L, 9), 1.0f);
                ctx->render->drawLine(a, b, c);
                return 0;
            }

            int lua_render_draw_box(lua_State *L)
            {
                LuaContext *ctx = context(L);
                if (!ctx || !ctx->render) return 0;
                Math::Vec3 c((float)luaL_checknumber(L, 1), (float)luaL_checknumber(L, 2), (float)luaL_checknumber(L, 3));
                Math::Vec3 h((float)luaL_checknumber(L, 4), (float)luaL_checknumber(L, 5), (float)luaL_checknumber(L, 6));
                Math::Color color(1, 1, 0, 1);
                if (lua_gettop(L) >= 9)
                    color = Math::Color((float)luaL_checknumber(L, 7), (float)luaL_checknumber(L, 8), (float)luaL_checknumber(L, 9), 1.0f);
                ctx->render->drawBox(Math::AABB{c - h, c + h, true}, color);
                return 0;
            }

            int lua_render_bake_ibl(lua_State *L)
            {
                LuaContext *ctx = context(L);
                if (!ctx || !ctx->render) { lua_pushboolean(L, 0); return 1; }
                const char *path = luaL_optstring(L, 1, "");
                Render::RenderSystem::IblBakeSettings cfg;
                if (lua_gettop(L) >= 2) cfg.cubemap_size = (uint32_t)luaL_optinteger(L, 2, cfg.cubemap_size);
                bool ok = path[0] ? ctx->render->bakeIBL(path, cfg) : ctx->render->bakeProceduralIBL(cfg);
                lua_pushboolean(L, ok ? 1 : 0);
                return 1;
            }

            //------------------------------------------------------------------
            // Resources
            //------------------------------------------------------------------
            int lua_load_model(lua_State *L)
            {
                LuaContext *ctx = context(L);
                const char *path = luaL_checkstring(L, 1);
                if (!ctx || !ctx->world || !ctx->render) return pushError(L, "genesis: engine context missing");

                std::shared_ptr<ModelData> model = ResourceIO::loadModel(path);
                if (!model)
                {
                    lua_pushnil(L);
                    lua_pushstring(L, "failed to load model");
                    return 2;
                }

                std::string name = ResourceIO::pathFilename(path);
                ECS::Entity entity = ctx->world->createEntity(name);
                ctx->world->addComponent<ECS::TransformComponent>(entity);

                ECS::MeshComponent mesh;
                mesh.model = model;
                mesh.visible = true;
                mesh.pick_id = entity.id + 1;
                ctx->world->addComponent<ECS::MeshComponent>(entity, mesh);

                std::vector<uint32_t> gpu_meshes = ctx->render->scene().uploadModel(*model, name);
                Render::RenderSystem::EntityMeshBinding binding;
                binding.entity = entity;
                binding.mesh_indices = gpu_meshes;
                ctx->render->bindEntityMeshes(binding);
                if (model->has_morph_targets)
                    if (auto *engine = Reflect::context().engine; engine && engine->hasAnimation())
                        engine->animation().setupModel(*ctx->world, entity);

                lua_pushinteger(L, (lua_Integer)entity.id);
                lua_pushinteger(L, (lua_Integer)model->meshes.size());
                return 2;
            }

            int lua_model_info(lua_State *L)
            {
                LuaContext *ctx = context(L);
                ECS::Entity e = toEntity(ctx, luaL_checkinteger(L, 1));
                ECS::MeshComponent *mesh = ctx && ctx->world ? ctx->world->getComponent<ECS::MeshComponent>(e) : nullptr;
                lua_newtable(L);
                if (!mesh || !mesh->model) return 1;
                lua_pushstring(L, mesh->model->name.c_str()); lua_setfield(L, -2, "name");
                lua_pushstring(L, mesh->model->importer.c_str()); lua_setfield(L, -2, "importer");
                lua_pushinteger(L, (lua_Integer)mesh->model->meshes.size()); lua_setfield(L, -2, "meshes");
                lua_pushinteger(L, (lua_Integer)mesh->model->materials.size()); lua_setfield(L, -2, "materials");
                size_t triangles = 0, vertices = 0;
                for (const auto &m : mesh->model->meshes)
                {
                    triangles += m.indices.size() / 3;
                    vertices += m.vertices.size();
                }
                lua_pushinteger(L, (lua_Integer)triangles); lua_setfield(L, -2, "triangles");
                lua_pushinteger(L, (lua_Integer)vertices); lua_setfield(L, -2, "vertices");
                return 1;
            }

            //------------------------------------------------------------------
            // RTTI: create / query full scene objects
            //------------------------------------------------------------------
            int lua_create_camera(lua_State *L)
            {
                LuaContext *ctx = context(L);
                if (!ctx || !ctx->world) return 0;
                ECS::Entity e = ctx->world->createEntity("ScriptCamera");
                ECS::TransformComponent t;
                if (lua_gettop(L) >= 3)
                    t.position = Math::Vec3((float)luaL_optnumber(L, 1, 0), (float)luaL_optnumber(L, 2, 0),
                                            (float)luaL_optnumber(L, 3, 6.0));
                else
                    t.position = Math::Vec3(0, 0, 6.0f);
                ctx->world->addComponent<ECS::TransformComponent>(e, t);
                ECS::CameraComponent cam;
                cam.fov_degrees = (float)luaL_optnumber(L, 4, 60.0);
                cam.near_plane = 0.05f;
                cam.far_plane = 300.0f;
                cam.active = true;
                ctx->world->addComponent<ECS::CameraComponent>(e, cam);
                lua_pushinteger(L, (lua_Integer)e.id);
                return 1;
            }

            int lua_create_light(lua_State *L)
            {
                LuaContext *ctx = context(L);
                if (!ctx || !ctx->world) return 0;
                ECS::Entity e = ctx->world->createEntity("ScriptLight");
                ECS::TransformComponent t;
                t.position = Math::Vec3((float)luaL_optnumber(L, 1, 0), (float)luaL_optnumber(L, 2, 4),
                                         (float)luaL_optnumber(L, 3, 0));
                ctx->world->addComponent<ECS::TransformComponent>(e, t);
                ECS::LightComponent light;
                light.type = (ECS::LightType)(int)luaL_optinteger(L, 4, 2); // 0 dir,1 point,2 spot
                light.color = Math::Color((float)luaL_optnumber(L, 5, 1), (float)luaL_optnumber(L, 6, 1),
                                           (float)luaL_optnumber(L, 7, 1));
                light.intensity = (float)luaL_optnumber(L, 8, 4);
                light.range = 20.0f;
                ctx->world->addComponent<ECS::LightComponent>(e, light);
                lua_pushinteger(L, (lua_Integer)e.id);
                return 1;
            }

            int lua_create_environment(lua_State *L)
            {
                LuaContext *ctx = context(L);
                if (!ctx || !ctx->world) return 0;
                ECS::Entity e = ctx->world->createEntity("ScriptEnvironment");
                ECS::EnvironmentComponent env;
                const char *hdr = luaL_optstring(L, 1, nullptr);
                if (hdr)
                {
                    std::string p(hdr);
                    env.hdr_equirect_path = ResourceIO::fileExists(p) ? p : "";
                }
                env.show_skybox = true;
                env.use_ibl = true;
                env.ibl_dirty = true;
                ctx->world->addComponent<ECS::EnvironmentComponent>(e, env);
                lua_pushinteger(L, (lua_Integer)e.id);
                return 1;
            }

            int lua_has_component(lua_State *L)
            {
                LuaContext *ctx = context(L);
                ECS::Entity e = toEntity(ctx, luaL_checkinteger(L, 1));
                const char *comp = luaL_checkstring(L, 2);
                bool has = false;
                if (ctx && ctx->world && ctx->world->isAlive(e))
                {
                    std::string c(comp);
                    has = (c == "Camera" && ctx->world->getComponent<ECS::CameraComponent>(e)) ||
                          (c == "Light" && ctx->world->getComponent<ECS::LightComponent>(e)) ||
                          (c == "Mesh" && ctx->world->getComponent<ECS::MeshComponent>(e)) ||
                          (c == "Transform" && ctx->world->getComponent<ECS::TransformComponent>(e)) ||
                          (c == "Environment" && ctx->world->getComponent<ECS::EnvironmentComponent>(e)) ||
                          (c == "Script" && ctx->world->getComponent<ECS::ScriptComponent>(e));
                }
                lua_pushboolean(L, has ? 1 : 0);
                return 1;
            }

            // Procedural mesh: genesis.create_mesh(shape, x,y,z, r,g,b, metallic, roughness)
            int lua_create_mesh(lua_State *L)
            {
                LuaContext *ctx = context(L);
                if (!ctx || !ctx->world || !ctx->render) return 0;
                const char *shape = luaL_checkstring(L, 1);
                float x = (float)luaL_optnumber(L, 2, 0), y = (float)luaL_optnumber(L, 3, 0), z = (float)luaL_optnumber(L, 4, 0);
                float r = (float)luaL_optnumber(L, 5, 0.8), g = (float)luaL_optnumber(L, 6, 0.8), b = (float)luaL_optnumber(L, 7, 0.8);
                float metallic = (float)luaL_optnumber(L, 8, 0.0);
                float roughness = (float)luaL_optnumber(L, 9, 0.5);

                MaterialData mat;
                mat.base_color_factor = Math::Color(r, g, b, 1.0f);
                mat.metallic_factor = metallic;
                mat.roughness_factor = roughness;

                std::shared_ptr<ModelData> model;
                std::string s(shape);
                if (s == "sphere")
                    model = Procedural::wrapMesh(Procedural::makeSphere(0.5f, 24, 16), mat, s);
                else if (s == "plane")
                    model = Procedural::wrapMesh(Procedural::makePlane(2.0f, 2.0f, 1), mat, s);
                else
                    model = Procedural::wrapMesh(Procedural::makeBox(1.0f, 1.0f, 1.0f), mat, s);

                ECS::Entity e = ctx->world->createEntity(s);
                ECS::TransformComponent t;
                t.position = Math::Vec3(x, y, z);
                ctx->world->addComponent<ECS::TransformComponent>(e, t);
                ECS::MeshComponent mc;
                mc.model = model;
                mc.pick_id = e.id + 1;
                ctx->world->addComponent<ECS::MeshComponent>(e, mc);
                std::vector<uint32_t> gpu = ctx->render->scene().uploadModel(*model, s);
                Render::RenderSystem::EntityMeshBinding binding;
                binding.entity = e;
                binding.mesh_indices = gpu;
                ctx->render->bindEntityMeshes(binding);
                lua_pushinteger(L, (lua_Integer)e.id);
                return 1;
            }

            //------------------------------------------------------------------
            // Materials (real-time, index into RenderScene)
            //------------------------------------------------------------------
            int lua_material_count(lua_State *L)
            {
                LuaContext *ctx = context(L);
                lua_pushinteger(L, (lua_Integer)(ctx && ctx->render ? ctx->render->scene().materialCount() : 0));
                return 1;
            }
            int lua_material_set_color(lua_State *L)
            {
                LuaContext *ctx = context(L);
                if (ctx && ctx->render)
                    ctx->render->scene().setMaterialBaseColor((int32_t)luaL_checkinteger(L, 1),
                        Math::Color((float)luaL_checknumber(L, 2), (float)luaL_checknumber(L, 3),
                                    (float)luaL_checknumber(L, 4), (float)luaL_optnumber(L, 5, 1.0)));
                return 0;
            }
            int lua_material_set_pbr(lua_State *L)
            {
                LuaContext *ctx = context(L);
                if (ctx && ctx->render)
                    ctx->render->scene().setMaterialPBR((int32_t)luaL_checkinteger(L, 1),
                        (float)luaL_optnumber(L, 2, 0), (float)luaL_optnumber(L, 3, 1));
                return 0;
            }
            int lua_material_set_emissive(lua_State *L)
            {
                LuaContext *ctx = context(L);
                if (ctx && ctx->render)
                    ctx->render->scene().setMaterialEmissive((int32_t)luaL_checkinteger(L, 1),
                        Math::Color((float)luaL_optnumber(L, 2, 0), (float)luaL_optnumber(L, 3, 0),
                                    (float)luaL_optnumber(L, 4, 0)), (float)luaL_optnumber(L, 5, 1));
                return 0;
            }

            //------------------------------------------------------------------
            // Command buffer: free 2D/3D draw commands (organise -> submit)
            //------------------------------------------------------------------
            // These legacy helpers record into the renderer's per-frame
            // immediate command buffers (cleared after every frame):
            //   2D -> CameraEvent::Overlay, 3D -> CameraEvent::AfterTransparent.
            Math::Color optColor(lua_State *L, int first, float a_default = 1.0f)
            {
                return Math::Color((float)luaL_optnumber(L, first, 1), (float)luaL_optnumber(L, first + 1, 1),
                                   (float)luaL_optnumber(L, first + 2, 1), (float)luaL_optnumber(L, first + 3, a_default));
            }

            int lua_cmd_clear(lua_State *L)
            {
                LuaContext *ctx = context(L);
                if (ctx && ctx->render)
                {
                    ctx->render->immediate(Render::CameraEvent::Overlay).clear();
                    ctx->render->immediate(Render::CameraEvent::AfterTransparent).clear();
                }
                return 0;
            }
            int lua_cmd_fill2d(lua_State *L)
            {
                LuaContext *ctx = context(L);
                if (ctx && ctx->render)
                    ctx->render->immediate(Render::CameraEvent::Overlay)
                        .drawRect((float)luaL_checknumber(L, 1), (float)luaL_checknumber(L, 2), (float)luaL_checknumber(L, 3),
                                  (float)luaL_checknumber(L, 4), optColor(L, 5));
                return 0;
            }
            int lua_cmd_line2d(lua_State *L)
            {
                LuaContext *ctx = context(L);
                if (ctx && ctx->render)
                    ctx->render->immediate(Render::CameraEvent::Overlay)
                        .drawLine2D(Math::Vec2((float)luaL_checknumber(L, 1), (float)luaL_checknumber(L, 2)),
                                    Math::Vec2((float)luaL_checknumber(L, 3), (float)luaL_checknumber(L, 4)), optColor(L, 5),
                                    2.0f);
                return 0;
            }
            int lua_cmd_quad3d(lua_State *L)
            {
                LuaContext *ctx = context(L);
                if (ctx && ctx->render)
                    ctx->render->immediate(Render::CameraEvent::AfterTransparent)
                        .drawQuad3D(Math::Vec3((float)luaL_checknumber(L, 1), (float)luaL_checknumber(L, 2),
                                               (float)luaL_checknumber(L, 3)),
                                    Math::Vec2((float)luaL_optnumber(L, 4, 0.2f), (float)luaL_optnumber(L, 5, 0.2f)),
                                    optColor(L, 6), true);
                return 0;
            }
            int lua_post_effect(lua_State *L)
            {
                LuaContext *ctx = context(L);
                if (ctx && ctx->render)
                {
                    lua_Integer e = luaL_optinteger(L, 1, 0);
                    if (e < 0 || e >= (lua_Integer)Render::PostEffect::Count) e = 0;
                    ctx->render->settings().post_effect = (Render::PostEffect)(uint32_t)e;
                }
                return 0;
            }

            //------------------------------------------------------------------
            // SDF text
            //------------------------------------------------------------------
            int lua_text2d(lua_State *L)
            {
                LuaContext *ctx = context(L);
                if (!ctx || !ctx->render) return 0;
                const char *str = luaL_checkstring(L, 4);
                ctx->render->immediate(Render::CameraEvent::Overlay)
                    .drawText(str, (float)luaL_checknumber(L, 1), (float)luaL_checknumber(L, 2), (float)luaL_optnumber(L, 3, 24),
                              optColor(L, 5));
                return 0;
            }
            int lua_text3d(lua_State *L)
            {
                LuaContext *ctx = context(L);
                if (!ctx || !ctx->render) return 0;
                const char *str = luaL_checkstring(L, 5);
                ctx->render->immediate(Render::CameraEvent::AfterTransparent)
                    .drawText3D(str, Math::Vec3((float)luaL_checknumber(L, 1), (float)luaL_checknumber(L, 2),
                                                (float)luaL_checknumber(L, 3)),
                                (float)luaL_optnumber(L, 4, 0.2f), optColor(L, 6));
                return 0;
            }

        } // namespace

        //==================================================================
        // ScriptSystem
        //==================================================================
        ScriptSystem::ScriptSystem() {}

        ScriptSystem::~ScriptSystem()
        {
            shutdown();
        }

        bool ScriptSystem::initialize(ECS::World *world, Render::RenderSystem *render, Platform::InputSystem *input)
        {
            world_ = world;
            render_ = render;
            input_ = input;

            lua_state_ = luaL_newstate();
            if (!lua_state_)
            {
                GEN_LOG_ERROR("[Lua] luaL_newstate failed");
                return false;
            }
            // Base + math + string + table are enough for gameplay scripts and
            // keep the sandbox tight (no io/os access).
            luaL_requiref(lua_state_, LUA_GNAME, luaopen_base, 1);
            luaL_requiref(lua_state_, LUA_MATHLIBNAME, luaopen_math, 1);
            luaL_requiref(lua_state_, LUA_STRLIBNAME, luaopen_string, 1);
            luaL_requiref(lua_state_, LUA_TABLIBNAME, luaopen_table, 1);
            lua_pop(lua_state_, 4);

            static LuaContext ctx; // stable address for the registry entry
            ctx.self = this;
            ctx.world = world_;
            ctx.render = render_;
            ctx.input = input_;
            lua_pushlightuserdata(lua_state_, &ctx);
            lua_setfield(lua_state_, LUA_REGISTRYINDEX, kContextKey);

            registerApi();
            // Generic RTTI binding: every reflected engine type (entities,
            // components, renderer, materials, command buffers, ...).
            openReflection(lua_state_);
            GEN_LOG_INFO("[Lua] %s ready (%s), %zu reflected types", LUA_VERSION, LUA_RELEASE,
                         Reflect::Registry::instance().types().size());
            return true;
        }

        void ScriptSystem::registerApi()
        {
            struct Entry { const char *name; lua_CFunction fn; };
            static const Entry entries[] = {
                {"log_info", lua_log_info},
                {"log_warn", lua_log_warn},
                {"log_error", lua_log_error},
                {"elapsed", lua_elapsed},
                {"frame", lua_frame},
                {"set_time_scale", lua_set_time_scale},
                {"entity_create", lua_entity_create},
                {"entity_destroy", lua_entity_destroy},
                {"entity_find", lua_entity_find},
                {"entity_count", lua_entity_count},
                {"entity_name", lua_entity_name},
                {"get_position", lua_get_position},
                {"set_position", lua_set_position},
                {"translate", lua_translate},
                {"get_rotation", lua_get_rotation},
                {"set_rotation", lua_set_rotation},
                {"rotate", lua_rotate},
                {"get_scale", lua_get_scale},
                {"set_scale", lua_set_scale},
                {"set_parent", lua_set_parent},
                {"light_set", lua_light_set},
                {"input_key", lua_input_key},
                {"body2d_state", bodyState},
                {"body2d_velocity", bodyVelocity},
                {"body2d_teleport", bodyTeleport},
                {"body2d_overlap", bodyOverlap},
                {"tile2d", tileAccess},
                {"screen_to_world2d", cameraUnproject},
                {"ui_clicked", lua_ui_clicked},
                {"ui_hovered", lua_ui_hovered},
                {"ui_changed", lua_ui_changed},
                {"ui_submitted", lua_ui_submitted},
                {"ui_checked", lua_ui_checked},
                {"ui_value", lua_ui_value},
                {"ui_text", lua_ui_text},
                {"ui_visible", lua_ui_visible},
                {"ui_scroll", lua_ui_scroll},
                {"ui_rect", lua_ui_rect},
                {"spawn_prefab", lua_spawn_prefab},
                {"prefab_child", lua_prefab_child},
                {"spawn_vfx", lua_spawn_vfx},
                {"vfx_play", lua_vfx_play},
                {"vfx_stop", lua_vfx_stop},
                {"vfx_restart", lua_vfx_restart},
                {"vfx_burst", lua_vfx_burst},
                {"vfx_finished", lua_vfx_finished},
                {"vfx_preset", lua_vfx_preset},
                {"vfx_clear_trail", lua_vfx_clear_trail},
                {"anim_play", lua_anim_play},
                {"anim_travel", lua_anim_travel},
                {"anim_state", lua_anim_state},
                {"anim_set_float", lua_anim_set_float},
                {"anim_get_float", lua_anim_get_float},
                {"anim_set_bool", lua_anim_set_bool},
                {"anim_trigger", lua_anim_trigger},
                {"anim_event", lua_anim_event},
                {"anim_load_graph", lua_anim_load_graph},
                {"nav_bake", lua_nav_bake},
                {"nav_set_target", lua_nav_set_target},
                {"nav_stop", lua_nav_stop},
                {"nav_find_path", lua_nav_find_path},
                {"nav_status", lua_nav_status},
                {"nav_remaining", lua_nav_remaining},
                {"bt_load", lua_bt_load},
                {"bt_set", lua_bt_set},
                {"bt_get", lua_bt_get},
                {"bt_status", lua_bt_status},
                {"bt_reset", lua_bt_reset},
                {"net_status", lua_net_status},
                {"net_input", lua_net_input},
                {"audio_load_bus_layout", lua_audio_load_bus_layout},
                {"audio_set_bus_db", lua_audio_set_bus_db},
                {"audio_get_bus_db", lua_audio_get_bus_db},
                {"audio_set_bus_mute", lua_audio_set_bus_mute},
                {"audio_set_bus_solo", lua_audio_set_bus_solo},
                {"audio_set_bus_bypass", lua_audio_set_bus_bypass},
                {"audio_set_bus_ducking", lua_audio_set_bus_ducking},
                {"audio_add_effect", lua_audio_add_effect},
                {"audio_set_effect_param", lua_audio_set_effect_param},
                {"audio_save_snapshot", lua_audio_save_snapshot},
                {"audio_apply_snapshot", lua_audio_apply_snapshot},
                {"audio_active_snapshot", lua_audio_active_snapshot},
                {"audio_bus_meter", lua_audio_bus_meter},
                {"audio_play_3d", lua_audio_play_3d},
                {"audio_player_info", lua_audio_player_info},
                {"memory_budget_snapshot", lua_memory_budget_snapshot},
                {"set_memory_budget", lua_set_memory_budget},
                {"enforce_memory_budget", lua_enforce_memory_budget},
                {"scene_closure_summary", lua_scene_closure_summary},
                {"preload_texture", lua_preload_texture},
                {"preload_cold_stress", lua_preload_cold_stress},
                {"preload_audio", lua_preload_audio},
                {"input_key_pressed", lua_input_key_pressed},
                {"input_mouse", lua_input_mouse},
                {"input_mouse_pos", lua_input_mouse_pos},
                {"input_mouse_delta", lua_input_mouse_delta},
                {"input_wheel", lua_input_wheel},
                {"render_set_exposure", lua_render_set_exposure},
                {"render_set_gamma", lua_render_set_gamma},
                {"render_set_tonemap", lua_render_set_tonemap},
                {"render_set_shading", lua_render_set_shading},
                {"render_set_wireframe", lua_render_set_wireframe},
                {"render_set_skybox", lua_render_set_skybox},
                {"render_set_env_intensity", lua_render_set_env_intensity},
                {"render_set_env_rotation", lua_render_set_env_rotation},
                {"render_set_ambient", lua_render_set_ambient},
                {"render_set_ibl", lua_render_set_ibl},
                {"render_stats", lua_render_stats},
                {"render_draw_line", lua_render_draw_line},
                {"render_draw_box", lua_render_draw_box},
                {"render_bake_ibl", lua_render_bake_ibl},
                {"load_model", lua_load_model},
                {"model_info", lua_model_info},
                // RTTI scene construction
                {"create_camera", lua_create_camera},
                {"create_light", lua_create_light},
                {"create_environment", lua_create_environment},
                {"create_mesh", lua_create_mesh},
                {"has_component", lua_has_component},
                // materials (real-time)
                {"material_count", lua_material_count},
                {"material_set_color", lua_material_set_color},
                {"material_set_pbr", lua_material_set_pbr},
                {"material_set_emissive", lua_material_set_emissive},
                // command buffer free draws
                {"cmd_clear", lua_cmd_clear},
                {"cmd_fill2d", lua_cmd_fill2d},
                {"cmd_line2d", lua_cmd_line2d},
                {"cmd_quad3d", lua_cmd_quad3d},
                {"post_effect", lua_post_effect},
                // SDF text
                {"text2d", lua_text2d},
                {"text3d", lua_text3d},
            };

            lua_newtable(lua_state_);
            for (const auto &e : entries)
            {
                lua_pushcfunction(lua_state_, e.fn);
                lua_setfield(lua_state_, -2, e.name);
            }
            // Version info so scripts can feature-detect.
            lua_pushstring(lua_state_, GENESIS_ENGINE_VERSION);
            lua_setfield(lua_state_, -2, "version");
            lua_pushstring(lua_state_, LUA_RELEASE);
            lua_setfield(lua_state_, -2, "lua_version");
            lua_setglobal(lua_state_, "genesis");
        }

        void ScriptSystem::shutdown()
        {
            if (!lua_state_) return;
            lua_close(lua_state_);
            lua_state_ = nullptr;
            environments_.clear();
        }

        void ScriptSystem::reportError(const std::string &message)
        {
            ++error_count_;
            errors_.push_back(message);
            if (errors_.size() > 100) errors_.erase(errors_.begin(), errors_.begin() + (errors_.size() - 100));
            GEN_LOG_ERROR("[Lua] %s", message.c_str());
        }

        bool ScriptSystem::executeString(const std::string &code, const std::string &name)
        {
            if (!lua_state_) return false;
            Render::RenderSystem::ScriptCommandScope commands(render_, this);
            Reflect::EngineContext &rctx = Reflect::context();
            lua_pushstring(lua_state_, rctx.engine ? rctx.engine->packageRoot().c_str() : "");
            lua_setglobal(lua_state_, "asset_root");
            int status = luaL_loadbuffer(lua_state_, code.c_str(), code.size(), name.c_str());
            if (status != LUA_OK)
            {
                reportError(lua_tostring(lua_state_, -1));
                lua_pop(lua_state_, 1);
                return false;
            }
            status = lua_pcall(lua_state_, 0, LUA_MULTRET, 0);
            if (status != LUA_OK)
            {
                reportError(lua_tostring(lua_state_, -1));
                lua_pop(lua_state_, 1);
                return false;
            }
            return true;
        }

        bool ScriptSystem::loadComponentScript(ECS::Entity entity, ECS::ScriptComponent &component)
        {
            if (!lua_state_ || component.language != ECS::ScriptLanguage::Lua) return false;

            std::string source;
            std::string chunk_name;
            if (!component.script_path.empty())
            {
                std::string resolved = component.script_path;
                if (!ResourceIO::fileExists(resolved) && !component.asset_root.empty())
                {
                    std::string candidate = ResourceIO::joinPath(component.asset_root, component.script_path);
                    if (ResourceIO::fileExists(candidate)) resolved = candidate;
                }
                if (!ResourceIO::fileExists(resolved) && Reflect::context().engine)
                {
                    Engine *eng = Reflect::context().engine;
                    if (!eng->packageRoot().empty())
                    {
                        std::string candidate = ResourceIO::joinPath(eng->packageRoot(), component.script_path);
                        if (ResourceIO::fileExists(candidate)) resolved = candidate;
                    }
                    if (!ResourceIO::fileExists(resolved) && !eng->config().asset_dir.empty())
                    {
                        std::string candidate = ResourceIO::joinPath(eng->config().asset_dir, component.script_path);
                        if (ResourceIO::fileExists(candidate)) resolved = candidate;
                    }
                }
                if (!ResourceIO::readFileText(resolved, source))
                {
                    reportError("cannot read script file: " + resolved);
                    return false;
                }
                chunk_name = "@" + resolved;
            }
            else if (!component.inline_code.empty())
            {
                source = component.inline_code;
                chunk_name = "=inline";
            }
            else
            {
                reportError("script component has neither a path nor inline code");
                return false;
            }

            lua_pushstring(lua_state_, component.asset_root.c_str());
            lua_setglobal(lua_state_, "asset_root");

            // Build a sandboxed environment so that several scripts cannot
            // clobber each other's globals.
            lua_newtable(lua_state_);                                  // env
            lua_newtable(lua_state_);                                  // metatable
            lua_pushglobaltable(lua_state_);
            lua_setfield(lua_state_, -2, "__index");
            lua_setmetatable(lua_state_, -2);
            // `this`: the entity that owns the script, as a reflected object.
            pushValue(lua_state_, Reflect::entityValue(world_, entity));
            lua_setfield(lua_state_, -2, "this");

            // Lua 5.4 dropped the `env` argument of lua_load: load the chunk
            // first, then replace its _ENV upvalue with our sandbox table.
            struct ChunkReader
            {
                const char *data;
                size_t size;
                bool done;
            };
            ChunkReader reader{source.c_str(), source.size(), false};
            int status = lua_load(lua_state_,
                                  [](lua_State *, void *ud, size_t *size) -> const char *
                                  {
                                      ChunkReader *r = static_cast<ChunkReader *>(ud);
                                      if (r->done) return nullptr;
                                      r->done = true;
                                      *size = r->size;
                                      return r->data;
                                  },
                                  &reader, chunk_name.c_str(), "t");
            if (status != LUA_OK)
            {
                reportError(std::string("load failed: ") + lua_tostring(lua_state_, -1));
                lua_pop(lua_state_, 2);
                return false;
            }
            // stack: env, chunk -> push a copy of env and install it as the
            // chunk's first upvalue (_ENV).  With the copy on top the function
            // sits at relative index -2.
            lua_pushvalue(lua_state_, -2);
            if (!lua_setupvalue(lua_state_, -2, 1))
            {
                reportError("chunk has no _ENV upvalue; cannot sandbox the script");
                lua_pop(lua_state_, 2);
                return false;
            }
            // The environment has a stable identity until its registry reference is released.
            // Include top-level code (and require) as well as start().
            const void *owner = lua_topointer(lua_state_, -2);
            Render::RenderSystem::ScriptCommandScope commands(render_, owner);
            status = lua_pcall(lua_state_, 0, 0, 0);
            if (status != LUA_OK)
            {
                if (render_) render_->clearScriptCommandBuffers(owner);
                reportError(std::string("chunk execution failed: ") + lua_tostring(lua_state_, -1));
                lua_pop(lua_state_, 2);
                return false;
            }
            // stack: env
            if (component.lua_ref >= 0) unloadComponentScript(component);
            lua_pushvalue(lua_state_, -1);
            component.lua_ref = luaL_ref(lua_state_, LUA_REGISTRYINDEX);
            lua_pop(lua_state_, 1);
            component.loaded = true;
            environments_[component.lua_ref] = owner;

            // start(entity_id) - keep the Lua stack balanced on every path.
            lua_rawgeti(lua_state_, LUA_REGISTRYINDEX, component.lua_ref); // [env]
            lua_getfield(lua_state_, -1, "start");                          // [env, start]
            if (lua_isfunction(lua_state_, -1))
            {
                lua_pushinteger(lua_state_, (lua_Integer)entity.id);        // [env, start, id]
                if (lua_pcall(lua_state_, 1, 0, 0) != LUA_OK)               // [env] (+err)
                {
                    reportError(std::string("start() failed: ") + lua_tostring(lua_state_, -1));
                    lua_pop(lua_state_, 1);
                }
                lua_pop(lua_state_, 1); // env
            }
            else
            {
                lua_pop(lua_state_, 2); // start + env
            }
            GEN_LOG_INFO("[Lua] loaded script for entity %u (%s)", entity.id, chunk_name.c_str());
            return true;
        }

        void ScriptSystem::unloadComponentScript(ECS::ScriptComponent &component)
        {
            if (!lua_state_ || component.lua_ref < 0) return;
            const auto it = environments_.find(component.lua_ref);
            if (it != environments_.end())
            {
                if (render_) render_->clearScriptCommandBuffers(it->second);
                luaL_unref(lua_state_, LUA_REGISTRYINDEX, it->first);
                environments_.erase(it);
            }
            component.lua_ref = -1;
            component.loaded = false;
        }

        void ScriptSystem::onWorldCleared()
        {
            if (!lua_state_) return;
            for (const auto &env : environments_)
                luaL_unref(lua_state_, LUA_REGISTRYINDEX, env.first);
            environments_.clear();
            clearModuleCache();
            lua_pushnil(lua_state_);
            lua_setglobal(lua_state_, "asset_root");
            time_scale_ = 1.0f;
        }

        void ScriptSystem::clearModuleCache()
        {
            clearLuaModuleCache(lua_state_);
        }

        bool ScriptSystem::callHook(ECS::ScriptComponent &component, const char *function, ECS::Entity entity, float delta_time)
        {
            if (!lua_state_ || component.lua_ref < 0) return false;
            lua_pushstring(lua_state_, component.asset_root.c_str());
            lua_setglobal(lua_state_, "asset_root");
            // stack: [env]
            lua_rawgeti(lua_state_, LUA_REGISTRYINDEX, component.lua_ref);
            Render::RenderSystem::ScriptCommandScope commands(render_, lua_topointer(lua_state_, -1));
            // stack: [env, hook]
            lua_getfield(lua_state_, -1, function);
            if (!lua_isfunction(lua_state_, -1))
            {
                lua_pop(lua_state_, 2); // hook + env
                return false;
            }
            lua_pushnumber(lua_state_, delta_time);
            lua_pushinteger(lua_state_, (lua_Integer)entity.id);
            // stack: [env, hook, dt, id] -> pcall pops hook+args
            int status = lua_pcall(lua_state_, 2, 0, 0);
            if (status != LUA_OK)
            {
                reportError(std::string(function) + "() failed: " + lua_tostring(lua_state_, -1));
                lua_pop(lua_state_, 1); // error message
            }
            lua_pop(lua_state_, 1); // env
            return true;
        }

        void ScriptSystem::update(ECS::World &world, float delta_time)
        {
            if (!lua_state_) return;
            auto start = std::chrono::steady_clock::now();

            elapsed_ += delta_time * time_scale_;
            ++frame_index_;

            // Load scripts that have not been compiled yet.
            world.each<ECS::ScriptComponent>([&](ECS::Entity e, ECS::ScriptComponent &c)
            {
                if (c.enabled && !c.loaded && c.language == ECS::ScriptLanguage::Lua &&
                    (!c.script_path.empty() || !c.inline_code.empty()))
                    loadComponentScript(e, c);
            });

            const float scaled = delta_time * time_scale_;
            world.each<ECS::ScriptComponent>([&](ECS::Entity e, ECS::ScriptComponent &c)
            {
                if (!c.enabled || !c.loaded || c.language != ECS::ScriptLanguage::Lua) return;
                callHook(c, "tick", e, scaled);
            });

            auto end = std::chrono::steady_clock::now();
            last_tick_ms_ = std::chrono::duration<double, std::milli>(end - start).count();
        }

        int ScriptSystem::callBehaviorCallback(ECS::Entity entity, const std::string &func_name)
        {
            if (!lua_state_ || func_name.empty()) return 3; // Failure
            auto tryEnv = [&](int env_ref) -> int {
                lua_rawgeti(lua_state_, LUA_REGISTRYINDEX, env_ref);
                lua_getfield(lua_state_, -1, func_name.c_str());
                if (!lua_isfunction(lua_state_, -1))
                {
                    lua_pop(lua_state_, 2);
                    return 0; // not found
                }
                lua_pushinteger(lua_state_, (lua_Integer)entity.id);
                if (lua_pcall(lua_state_, 1, 1, 0) != LUA_OK)
                {
                    const char *err = lua_tostring(lua_state_, -1);
                    reportError(std::string("BT LuaCallback '") + func_name + "': " + (err ? err : "error"));
                    lua_pop(lua_state_, 2);
                    return 3;
                }
                int out = 2; // default Success if nil? treat boolean/string explicitly
                if (lua_isboolean(lua_state_, -1)) out = lua_toboolean(lua_state_, -1) ? 2 : 3;
                else if (lua_isstring(lua_state_, -1))
                {
                    const std::string s = lua_tostring(lua_state_, -1);
                    if (s == "running" || s == "Running") out = 1;
                    else if (s == "success" || s == "Success") out = 2;
                    else out = 3;
                }
                else if (lua_isinteger(lua_state_, -1))
                {
                    const int iv = (int)lua_tointeger(lua_state_, -1);
                    out = (iv >= 1 && iv <= 3) ? iv : 3;
                }
                else out = 3;
                lua_pop(lua_state_, 2);
                return out;
            };
            // Check entity's own script environment first, then any loaded scene script environment.
            if (world_ && entity.valid())
            {
                if (const auto *sc = world_->getComponent<ECS::ScriptComponent>(entity); sc && sc->loaded && sc->lua_ref >= 0)
                    if (int r = tryEnv(sc->lua_ref); r != 0) return r;
            }
            for (const auto &kv : environments_)
                if (int r = tryEnv(kv.first); r != 0) return r;
            return 3;
        }

    } // namespace Script
} // namespace Genesis
