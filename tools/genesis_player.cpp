/*
 * Genesis Render - Standalone Game Player, API Schema Exporter & Headless Playtest IPC Driver
 *
 * Modes:
 *   1. API reflection dump (no GPU required):
 *      genesis_player --dump-api-schema [output.json]
 *
 *   2. Direct play / headless capture:
 *      genesis_player --project <dir|genesis.project.json> | --scene <file.scene.json> | --package <file.gpkg>
 *                     [--backend metal|gl|vulkan|webgpu] [--headless] [--width W] [--height H]
 *                     [--frames N] [--fixed-dt DT] [--screenshot out.png]
 *
 *   3. Automated Playtest IPC (line-delimited JSON-RPC over stdin/stdout, logs forced to stderr):
 *      genesis_player --playtest-ipc [--backend metal|gl|vulkan|webgpu]
 *      Operations: open, act, inspect, profile, capture, captureFrame, reset, close
 */
#include "animation/animation_system.hpp"
#include "audio/audio.hpp"
#include "assets/asset_pipeline.hpp"
#include "debug/frame_profile.hpp"
#include "engine/engine.hpp"
#include "foundation_layer/genesis_log.hpp"
#include "game/game_storage.hpp"
#include "game/game_ui.hpp"
#include "game/ui_layout.hpp"
#include "game/project_manifest.hpp"
#ifndef GENESIS_SKIP_BUILTIN
#include "builtin_game_runtime.hpp"
#endif
#include "reflection/engine_bindings.hpp"
#include "resource/asset_package.hpp"
#include "resource/builtin_game_package.hpp"
#include "resource/resource_types.hpp"
#include "scene/scene_loader.hpp"
#include "script/js_system.hpp"
#include "script/script_system.hpp"
#include "vision/vision_system.hpp"

#include "external/json.hpp"

#include <SDL2/SDL.h>
#if !defined(__EMSCRIPTEN__) && !defined(GENESIS_MOBILE) && (defined(__APPLE__) || defined(__linux__))
#include <sys/resource.h>
#endif
#if defined(GENESIS_MOBILE)
#include "mobile_boot.hpp"
#if GENESIS_MOBILE_PROFILE
#include "mobile_profile.hpp"
#endif
#endif
#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using namespace Genesis;
using Json = nlohmann::json;

#ifndef GENESIS_ASSET_DIR
#define GENESIS_ASSET_DIR "assets"
#endif

namespace
{
    RHI::BackendType defaultBackend()
    {
#if GENESIS_RHI_METAL
        return RHI::BackendType::Metal;
#elif GENESIS_RHI_OPENGL
        return RHI::BackendType::OpenGL;
#elif GENESIS_RHI_VULKAN
        return RHI::BackendType::Vulkan;
#else
        return RHI::BackendType::WebGPU;
#endif
    }

    bool parseBackend(const std::string &name, RHI::BackendType &out)
    {
        std::string s = name;
        for (char &c : s) c = (char)std::tolower((unsigned char)c);
        if (s == "gl" || s == "opengl") { out = RHI::BackendType::OpenGL; return true; }
        if (s == "vk" || s == "vulkan") { out = RHI::BackendType::Vulkan; return true; }
        if (s == "mtl" || s == "metal") { out = RHI::BackendType::Metal; return true; }
        if (s == "wgpu" || s == "webgpu") { out = RHI::BackendType::WebGPU; return true; }
        return false;
    }

    // Let projects that explicitly bind Escape receive it (e.g. a pause menu).
    // Unbound projects, loose scenes and legacy packages retain Esc-to-quit.
    bool bindsEscape(const Game::ProjectManifest &manifest)
    {
        for (const auto &action : manifest.input_actions)
            for (const auto &key : action.second)
                if (SDL_strcasecmp(key.c_str(), "escape") == 0 || SDL_strcasecmp(key.c_str(), "esc") == 0)
                    return true;
        return false;
    }

    SDL_Scancode parseScancode(const std::string &name)
    {
        if (name.empty()) return SDL_SCANCODE_UNKNOWN;
        std::string s = name;
        for (char &c : s) c = (char)std::tolower((unsigned char)c);
        if (s == "space" || s == " ") return SDL_SCANCODE_SPACE;
        if (s == "enter" || s == "return") return SDL_SCANCODE_RETURN;
        if (s == "esc" || s == "escape") return SDL_SCANCODE_ESCAPE;
        if (s == "tab") return SDL_SCANCODE_TAB;
        if (s == "backspace") return SDL_SCANCODE_BACKSPACE;
        if (s == "up" || s == "arrowup") return SDL_SCANCODE_UP;
        if (s == "down" || s == "arrowdown") return SDL_SCANCODE_DOWN;
        if (s == "left" || s == "arrowleft") return SDL_SCANCODE_LEFT;
        if (s == "right" || s == "arrowright") return SDL_SCANCODE_RIGHT;
        if (s == "shift" || s == "lshift" || s == "shiftleft") return SDL_SCANCODE_LSHIFT;
        if (s == "rshift" || s == "shiftright") return SDL_SCANCODE_RSHIFT;
        if (s == "ctrl" || s == "lctrl" || s == "controlleft") return SDL_SCANCODE_LCTRL;
        if (s == "alt" || s == "lalt" || s == "altleft") return SDL_SCANCODE_LALT;
        if (s.size() == 4 && s.rfind("key", 0) == 0) s = s.substr(3);
        if (s.size() == 6 && s.rfind("digit", 0) == 0) s = s.substr(5);
        SDL_Scancode sc = SDL_GetScancodeFromName(s.c_str());
        if (sc != SDL_SCANCODE_UNKNOWN) return sc;
        return SDL_GetScancodeFromName(name.c_str());
    }

    //------------------------------------------------------------------
    // Authoritative Reflection API Schema Exporter (no GPU needed)
    //------------------------------------------------------------------
    Json buildApiSchemaJson()
    {
        Reflect::registerEngineTypes();
        Json root;
        root["schema_version"] = 1;
        root["engine"] = "Genesis-Render";
        root["globals"] = Json{
            {"engine", "Engine"},
            {"world", "World"},
            {"renderer", "Renderer"},
            {"settings", "RenderSettings"},
            {"input", "Input"},
            {"physics", "Physics"},
            {"audio", "AudioServer"},
            {"storage", "Storage"},
            {"game_ui", "GameUI"},
        };
        root["builtin_functions"] = Json::array({
            Json{{"name", "entity"}, {"signature", "(int id) -> Entity"}, {"description", "look up entity by numeric id"}},
            Json{{"name", "asset"}, {"signature", "(string rel_path) -> string"}, {"description", "resolve asset path relative to asset_root"}},
            Json{{"name", "asset_text"}, {"signature", "(string rel_path) -> string|nil"}, {"description", "read text file relative to asset_root"}},
            Json{{"name", "require"}, {"signature", "(string module_name) -> any"}, {"description", "load sandboxed Lua module under scripts/"}},
            Json{{"name", "print"}, {"signature", "(...)"}, {"description", "log values to the engine console"}},
        });

        Json fns = Json::array();
        for (const auto &kv : Reflect::Registry::instance().functions())
        {
            fns.push_back(Json{
                {"name", kv.second.name},
                {"signature", kv.second.signature},
                {"description", kv.second.description},
            });
        }
        root["functions"] = std::move(fns);

        Json types = Json::object();
        for (const Reflect::TypeInfo *t : Reflect::Registry::instance().types())
        {
            Json tj;
            tj["description"] = t->description;
            if (t->base) tj["base"] = t->base->name;
            if (t->constructor) tj["constructor"] = t->constructor_signature;

            Json props = Json::array();
            for (const Reflect::PropertyInfo *p : t->allProperties())
            {
                Json pj;
                pj["name"] = p->name;
                pj["type"] = Reflect::valueTypeName(p->type);
                if (!p->object_type.empty()) pj["object_type"] = p->object_type;
                pj["readonly"] = p->readOnly();
                if (!p->description.empty()) pj["description"] = p->description;
                if (!p->enum_names.empty()) pj["enum"] = p->enum_names;
                if (p->min != p->max) pj["range"] = Json::array({p->min, p->max});
                props.push_back(std::move(pj));
            }
            tj["properties"] = std::move(props);

            Json methods = Json::array();
            for (const Reflect::MethodInfo *m : t->allMethods())
            {
                Json mj;
                mj["name"] = m->name;
                mj["signature"] = m->signature;
                if (!m->description.empty()) mj["description"] = m->description;
                methods.push_back(std::move(mj));
            }
            tj["methods"] = std::move(methods);
            types[t->name] = std::move(tj);
        }
        root["types"] = std::move(types);
        return root;
    }

    //------------------------------------------------------------------
    // Lua -> JSON conversion for `__GENESIS_PLAYTEST__.snapshot()`
    //------------------------------------------------------------------
    Json luaValueToJson(lua_State *L, int idx, int depth = 0)
    {
        if (depth > 8) return nullptr;
        const int abs_idx = lua_absindex(L, idx);
        const int t = lua_type(L, abs_idx);
        switch (t)
        {
        case LUA_TNIL: return nullptr;
        case LUA_TBOOLEAN: return lua_toboolean(L, abs_idx) != 0;
        case LUA_TNUMBER:
            if (lua_isinteger(L, abs_idx)) return (int64_t)lua_tointeger(L, abs_idx);
            return lua_tonumber(L, abs_idx);
        case LUA_TSTRING:
        {
            size_t len = 0;
            const char *s = lua_tolstring(L, abs_idx, &len);
            return std::string(s ? s : "", len);
        }
        case LUA_TTABLE:
        {
            // Detect sequential 1..N array vs map
            bool is_array = true;
            size_t count = 0;
            lua_Integer max_k = 0;
            lua_pushnil(L);
            while (lua_next(L, abs_idx) != 0)
            {
                if (lua_type(L, -2) == LUA_TNUMBER && lua_isinteger(L, -2))
                {
                    lua_Integer k = lua_tointeger(L, -2);
                    if (k <= 0) is_array = false;
                    else if (k > max_k) max_k = k;
                }
                else
                {
                    is_array = false;
                }
                ++count;
                lua_pop(L, 1);
            }
            if (count > 0 && is_array && (size_t)max_k == count)
            {
                Json arr = Json::array();
                for (lua_Integer i = 1; i <= max_k; ++i)
                {
                    lua_rawgeti(L, abs_idx, i);
                    arr.push_back(luaValueToJson(L, -1, depth + 1));
                    lua_pop(L, 1);
                }
                return arr;
            }
            Json obj = Json::object();
            lua_pushnil(L);
            while (lua_next(L, abs_idx) != 0)
            {
                std::string key;
                if (lua_type(L, -2) == LUA_TSTRING) key = lua_tostring(L, -2);
                else if (lua_type(L, -2) == LUA_TNUMBER) key = std::to_string(lua_tointeger(L, -2));
                else key = "<key>";
                obj[key] = luaValueToJson(L, -1, depth + 1);
                lua_pop(L, 1);
            }
            return obj;
        }
        default:
            return std::string(luaL_typename(L, abs_idx));
        }
    }

    // Looks up `__GENESIS_PLAYTEST__[method]` in _G first, then in each loaded
    // Lua ScriptComponent's sandboxed environment table.
    bool invokePlaytestBridgeLua(Engine &engine, const std::string &method, const Json &arg,
                                 Json &result_out, std::string &error_out)
    {
        if (!engine.hasScript() || !engine.script().state()) return false;
        lua_State *L = engine.script().state();

        auto tryTableAtTop = [&]() -> bool
        {
            if (!lua_istable(L, -1))
            {
                lua_pop(L, 1);
                return false;
            }
            lua_getfield(L, -1, method.c_str());
            if (!lua_isfunction(L, -1))
            {
                lua_pop(L, 2);
                return false;
            }
            int nargs = 0;
            if (!arg.is_null())
            {
                if (arg.is_number_integer()) { lua_pushinteger(L, arg.get<int64_t>()); nargs = 1; }
                else if (arg.is_number()) { lua_pushnumber(L, arg.get<double>()); nargs = 1; }
                else if (arg.is_boolean()) { lua_pushboolean(L, arg.get<bool>() ? 1 : 0); nargs = 1; }
                else if (arg.is_string())
                {
                    const std::string s = arg.get<std::string>();
                    lua_pushlstring(L, s.data(), s.size());
                    nargs = 1;
                }
            }
            if (lua_pcall(L, nargs, 1, 0) != LUA_OK)
            {
                error_out = lua_tostring(L, -1) ? lua_tostring(L, -1) : "bridge lua error";
                lua_pop(L, 2); // error + table
                return true;
            }
            result_out = luaValueToJson(L, -1);
            lua_pop(L, 2); // retval + table
            return true;
        };

        // 1. Check _G.__GENESIS_PLAYTEST__
        lua_getglobal(L, "__GENESIS_PLAYTEST__");
        if (tryTableAtTop()) return true;

        // 2. Check each loaded ScriptComponent's sandbox env
        bool invoked = false;
        engine.world().each<ECS::ScriptComponent>([&](ECS::Entity, ECS::ScriptComponent &sc)
                                                  {
            if (invoked || !sc.loaded || sc.language != ECS::ScriptLanguage::Lua || sc.lua_ref < 0) return;
            lua_rawgeti(L, LUA_REGISTRYINDEX, sc.lua_ref);
            if (lua_istable(L, -1))
            {
                lua_getfield(L, -1, "__GENESIS_PLAYTEST__");
                lua_remove(L, -2); // remove env, keep __GENESIS_PLAYTEST__
                if (tryTableAtTop()) invoked = true;
            }
            else
            {
                lua_pop(L, 1);
            }
        });
        return invoked;
    }

    // Symmetric JS playtest bridge fallback when V8 JavaScript scripts define
    // `globalThis.__GENESIS_PLAYTEST__` (or `var __GENESIS_PLAYTEST__`).
    bool invokePlaytestBridgeJs(Engine &engine, const std::string &method, const Json &arg,
                                Json &result_out, std::string &error_out)
    {
        if (!engine.hasJS() || !engine.js().available()) return false;
        const std::string arg_js = arg.is_null() ? "" : arg.dump();
        const std::string snippet =
            "(function(){"
            "if (typeof __GENESIS_PLAYTEST__ === 'object' && __GENESIS_PLAYTEST__ && "
            "typeof __GENESIS_PLAYTEST__[" + Json(method).dump() + "] === 'function') {"
            "var r = __GENESIS_PLAYTEST__[" + Json(method).dump() + "](" + arg_js + ");"
            "return JSON.stringify({found:true, value: (r === undefined ? null : r)});"
            "} return JSON.stringify({found:false});"
            "})()";

        bool invoked = false;
        engine.world().each<ECS::ScriptComponent>([&](ECS::Entity ent, ECS::ScriptComponent &sc)
                                                  {
            if (invoked || !sc.loaded || sc.language != ECS::ScriptLanguage::JavaScript) return;
            if (!engine.js().executeInScript(ent, snippet, "=playtest_bridge"))
            {
                error_out = "JS playtest bridge threw an exception";
                invoked = true;
                return;
            }
            try
            {
                Json parsed = Json::parse(engine.js().lastResult());
                if (parsed.value("found", false))
                {
                    result_out = parsed.contains("value") ? parsed["value"] : Json(nullptr);
                    invoked = true;
                }
            }
            catch (const std::exception &ex)
            {
                error_out = std::string("JS playtest bridge JSON parse error: ") + ex.what();
                invoked = true;
            }
        });
        return invoked;
    }

    bool invokePlaytestBridge(Engine &engine, const std::string &method, const Json &arg,
                              Json &result_out, std::string &error_out)
    {
        if (invokePlaytestBridgeLua(engine, method, arg, result_out, error_out)) return true;
        return invokePlaytestBridgeJs(engine, method, arg, result_out, error_out);
    }

    struct CaptureStats
    {
        bool ok = false;
        uint32_t width = 0;
        uint32_t height = 0;
        double mean_luminance = 0.0;
        double non_black_ratio = 0.0;
        bool is_blank = true;
        std::string saved_path;
    };

    CaptureStats captureAndAnalyze(Engine &engine, const std::string &out_path)
    {
        CaptureStats st;
        std::vector<uint8_t> rgba;
        if (!engine.captureFrame(rgba, st.width, st.height) || rgba.empty() || st.width == 0 || st.height == 0)
            return st;

        const size_t n_px = (size_t)st.width * (size_t)st.height;
        double lum_sum = 0.0;
        size_t non_black = 0;
        uint8_t r0 = rgba[0], g0 = rgba[1], b0 = rgba[2];
        bool uniform = true;
        for (size_t i = 0; i < n_px; ++i)
        {
            const uint8_t r = rgba[i * 4 + 0];
            const uint8_t g = rgba[i * 4 + 1];
            const uint8_t b = rgba[i * 4 + 2];
            if (uniform && (std::abs((int)r - (int)r0) > 2 || std::abs((int)g - (int)g0) > 2 || std::abs((int)b - (int)b0) > 2))
                uniform = false;
            const double lum = (0.2126 * r + 0.7152 * g + 0.0722 * b) / 255.0;
            lum_sum += lum;
            if (lum > 0.01) ++non_black;
        }
        st.mean_luminance = lum_sum / (double)n_px;
        st.non_black_ratio = (double)non_black / (double)n_px;
        st.is_blank = uniform || (st.non_black_ratio < 0.001);

        if (!out_path.empty())
        {
            std::error_code ec;
            const std::filesystem::path p(out_path);
            if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
            if (ResourceIO::writeImagePNG(out_path, st.width, st.height, rgba.data()))
            {
                st.saved_path = out_path;
                st.ok = true;
            }
        }
        else
        {
            st.ok = true;
        }
        return st;
    }

    //------------------------------------------------------------------
    // Session Manager shared by direct & Playtest IPC modes
    //------------------------------------------------------------------
    // Only the caller may opt in. Never accept addresses from a game package or IPC request.
    struct NetOptions
    {
        Net::Role role = Net::Role::Offline;
        std::string address;
        int port = 0;

        bool parse(Net::Role requested, const std::string &arg)
        {
            const auto sep = arg.find(':');
            if (role != Net::Role::Offline || sep == std::string::npos || !sep ||
                sep + 1 == arg.size() || arg.size() - sep > 6) return false;
            for (size_t i = sep + 1; i < arg.size(); ++i)
            {
                if (arg[i] < '0' || arg[i] > '9') return false;
                port = port * 10 + (arg[i] - '0');
            }
            if (port > 65535 || (!port && requested == Net::Role::Client)) return false;
            role = requested;
            address = arg.substr(0, sep);
            return true;
        }
    };

    struct PlayerSession
    {
        NetOptions network;
#if GENESIS_MOBILE_PROFILE
        double package_ms = 0, first_tick_ms = 0;
#endif

        bool startNetwork(std::string &error_out)
        {
            if (network.role == Net::Role::Offline) return true;
            auto &net = engine->multiplayer();
            if (net.open(engine->world(), network.role, network.address, network.port)) return true;
            error_out = "Multiplayer: " + net.status().message;
            return false;
        }

        std::unique_ptr<Engine> engine;
#ifndef GENESIS_SKIP_BUILTIN
        enum class BuiltinMode
        {
            None = 0,
            FlappyBird,
            Gomoku,
        };

        BuiltinMode builtin_mode = BuiltinMode::None;
        Demo::FlappyBirdGame flappy;
        Demo::GomokuGame gomoku;
        Render::CommandBufferPtr builtin_cb;
        Platform::Timer builtin_timer;
#endif
        std::string project_path;
        std::string scene_path;
        std::string package_path;
        std::string asset_root;
        std::string storage_namespace;
        std::string audio_bus_layout;
        RHI::BackendType backend = defaultBackend();
        uint32_t width = 640;
        uint32_t height = 360;
        bool headless = true;
        float fixed_dt = 1.0f / 60.0f;
        uint32_t seed = 42;
        uint32_t capture_seq = 0;

        void close()
        {
#ifndef GENESIS_SKIP_BUILTIN
            builtin_mode = BuiltinMode::None;
            builtin_cb.reset();
#endif
            if (engine)
            {
                engine->shutdown();
                engine.reset();
            }
        }

        void requestCameraConsent()
        {
            if (!engine || headless || fixed_dt > 0 || !Vision::VisionSystem::requested(engine->world())) return;
            const SDL_MessageBoxButtonData buttons[] = {
                {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Play without camera"},
                {0, 1, "Enable camera"}
            };
            const SDL_MessageBoxData dialog = {
                SDL_MESSAGEBOX_INFORMATION, nullptr, "Genesis Player - Camera",
                "Allow this game to use the camera for a live image and local tracking?\n"
                "Only enable this for games you trust. Access ends when you leave the scene.",
                2, buttons, nullptr};
            int response = 0;
            if (SDL_ShowMessageBox(&dialog, &response) == 0 && response == 1)
                engine->vision().allowCamera(engine->world(), ResourceIO::joinPath(GENESIS_ASSET_DIR, "vision"));
        }

        void resetRenderStateForScene()
        {
            if (!engine) return;
            auto &rs = engine->render();
            const uint32_t keep_w = rs.settings().hdr_width;
            const uint32_t keep_h = rs.settings().hdr_height;
            rs.releaseIBL();
            rs.settings() = Render::RenderSettings{};
            rs.settings().hdr_width = keep_w;
            rs.settings().hdr_height = keep_h;
        }

#ifndef GENESIS_SKIP_BUILTIN
        void stepBuiltinGame(float dt)
        {
            if (!engine || builtin_mode == BuiltinMode::None || !builtin_cb) return;
            auto &input = engine->input();
            const uint32_t w = engine->render().logicalWidth();
            const uint32_t h = engine->render().logicalHeight();
            const std::string be = RHI::backendTypeName(engine->device()->backend());

            if (builtin_mode == BuiltinMode::FlappyBird)
            {
                if (input.keyPressed(SDL_SCANCODE_R)) flappy.restart();
                if (input.keyPressed(SDL_SCANCODE_P)) flappy.togglePause();
                const bool flap = input.keyPressed(SDL_SCANCODE_SPACE) ||
                                  input.keyPressed(SDL_SCANCODE_W) ||
                                  input.keyPressed(SDL_SCANCODE_UP) ||
                                  input.mousePressed(0);
                if (flap) flappy.flap();
                flappy.update(dt);
                builtin_cb->clear();
                flappy.render(*builtin_cb, w, h, be);
            }
            else if (builtin_mode == BuiltinMode::Gomoku)
            {
                if (input.keyPressed(SDL_SCANCODE_R)) gomoku.restart();
                if (input.keyPressed(SDL_SCANCODE_U) || input.keyPressed(SDL_SCANCODE_Z)) gomoku.undo();
                const Math::Vec2 mouse = input.mousePosition();
#if defined(GENESIS_MOBILE)
                const float mx = mouse.x, my = mouse.y;
#else
                const float sx = engine->window().width() > 0 ? (float)w / (float)engine->window().width() : 1.0f;
                const float sy = engine->window().height() > 0 ? (float)h / (float)engine->window().height() : 1.0f;
                const float mx = mouse.x * sx;
                const float my = mouse.y * sy;
#endif
                uint32_t row = 0, col = 0;
                const bool on_board = gomoku.screenToBoard(mx, my, w, h, row, col);
                if (on_board) gomoku.setHover((int)row, (int)col);
                else gomoku.setHover(-1, -1);
                const bool restart_hover = gomoku.hoverRestart(mx, my, w, h);
                if (input.mousePressed(0))
                {
                    if (restart_hover) gomoku.restart();
                    else if (on_board) gomoku.placeHuman(row, col);
                }
                gomoku.update(dt);
                builtin_cb->clear();
                gomoku.render(*builtin_cb, w, h, be);
            }
        }

#endif
        bool tickOnce()
        {
            if (!engine) return false;
#ifndef GENESIS_SKIP_BUILTIN
#if defined(GENESIS_MOBILE)
            if (engine->inBackground())
            {
                // SDL still needs to deliver foreground events, but built-in
                // games advance outside Engine::updateSimulation.
                const bool alive = engine->tick();
                builtin_timer.tick();
                return alive;
            }
#endif
            const float dt = fixed_dt > 0.0f ? fixed_dt : std::clamp((float)builtin_timer.tick(), 0.001f, 0.05f);
            if (builtin_mode != BuiltinMode::None)
                stepBuiltinGame(dt);
#endif
            return engine->tick();
        }

        bool open(const Json &params, std::string &error_out, Json *scene_ui = nullptr)
        {
            close();

            project_path = params.value("project", std::string());
            scene_path = params.value("scene", std::string());
            package_path = params.value("package", std::string());
            asset_root = params.value("asset_root", std::string());
            storage_namespace.clear();
            audio_bus_layout.clear();
            width = params.value("width", 640u);
            height = params.value("height", 360u);
            headless = params.value("headless", true);
            fixed_dt = params.value("fixed_dt", 1.0f / 60.0f);
            seed = params.value("seed", 42u);
            if (params.contains("backend") && params["backend"].is_string())
            {
                if (!parseBackend(params["backend"].get<std::string>(), backend))
                {
                    error_out = "unknown backend: " + params["backend"].get<std::string>();
                    return false;
                }
            }

            std::string app_name = "Genesis Player";
            bool quit_on_escape = true;
            if (!project_path.empty())
            {
                Game::ProjectManifest manifest;
                if (!Game::ProjectManifest::loadFromPath(project_path, manifest, &error_out))
                    return false;
                std::vector<std::string> errs;
                if (!Game::ProjectManifest::validate(manifest, errs))
                {
                    error_out = errs.empty() ? "invalid project manifest" : errs[0];
                    return false;
                }
                app_name = manifest.window_title.empty() ? manifest.name : manifest.window_title;
                quit_on_escape = !bindsEscape(manifest);
                if (!params.contains("width")) width = manifest.window_width;
                if (!params.contains("height")) height = manifest.window_height;
                if (!params.contains("fixed_dt")) fixed_dt = manifest.playtest_fixed_dt;
                if (!params.contains("seed")) seed = manifest.playtest_seed;
                if (asset_root.empty()) asset_root = manifest.resolvedAssetRoot();
                if (scene_path.empty()) scene_path = manifest.resolvedEntryScene();
                audio_bus_layout = manifest.resolvedAudioBusLayout();
                storage_namespace = manifest.storage_namespace.empty() ? manifest.name : manifest.storage_namespace;
            }

            if (asset_root.empty()) asset_root = GENESIS_ASSET_DIR;

            EngineConfig cfg;
#if defined(GENESIS_MOBILE)
            cfg.effect_tier = Render::parseTier(GENESIS_MOBILE_TIER);
            const std::string quality = GENESIS_MOBILE_QUALITY;
            if (quality == "adaptive") cfg.resolution_preset = Render::ResolutionPreset::Adaptive;
            if (quality == "quality") cfg.resolution_preset = Render::ResolutionPreset::Quality;
            if (quality == "performance") cfg.resolution_preset = Render::ResolutionPreset::Performance;
#endif
            if (params.contains("tier"))
            {
                if (!params["tier"].is_string() ||
                    (cfg.effect_tier = Render::parseTier(params["tier"].get<std::string>())) == Render::EffectTier::Inherit)
                {
                    error_out = "Expected tier scene, auto, low, medium or high";
                    return false;
                }
            }
            cfg.app_name = app_name;
            cfg.isolate_package_cache = network.role != Net::Role::Offline;
            cfg.quit_on_escape = quit_on_escape;
            cfg.asset_dir = asset_root;
            cfg.width = width;
            cfg.height = height;
            cfg.backend = backend;
            cfg.headless = headless;
            cfg.enable_ui = false;
            cfg.enable_script = true;
            cfg.vsync = !headless;
            cfg.fixed_delta_time = fixed_dt;
            const std::string font_candidate = ResourceIO::joinPath(asset_root, "fonts/DejaVuSans.ttf");
            const std::string fallback_font = ResourceIO::joinPath(GENESIS_ASSET_DIR, "fonts/DejaVuSans.ttf");
            if (ResourceIO::fileExists(font_candidate)) cfg.sdf_font_path = font_candidate;
            else if (ResourceIO::fileExists(fallback_font)) cfg.sdf_font_path = fallback_font;

            engine = std::make_unique<Engine>();
            if (!engine->initialize(cfg))
            {
                error_out = "Engine::initialize failed on backend " + std::string(RHI::backendTypeName(backend));
                engine.reset();
                return false;
            }
            if (headless && params.value("touch", false))
                engine->input().setTouchViewport(engine->render().logicalWidth(), engine->render().logicalHeight());
            // The regression runner supplies a fresh save directory for each
            // Player. Never load a previous score or write back to the user's save.
            const auto scratch = headless ? params.value("save_root", std::string()) : std::string();
            if (engine->hasStorage() && (!scratch.empty() || !storage_namespace.empty()))
                engine->storage().configure(scratch.empty() ? asset_root : scratch,
                    storage_namespace.empty() ? app_name : storage_namespace);
            if (!audio_bus_layout.empty() && engine->hasAudio())
                engine->audio().loadBusLayoutFile(audio_bus_layout);

            if (!loadInitialContent(error_out) || !startNetwork(error_out))
            {
                close();
                return false;
            }

            // IPC only: distinguish authored widgets (including hidden prefab children)
            // from controls created on the first script tick.
            if (scene_ui)
            {
                auto &world = engine->world();
                world.each<ECS::UIWidgetComponent>([&](ECS::Entity e, ECS::UIWidgetComponent &w) {
                    // Include one overflow entry so the verifier cannot accept a truncated list.
                    if (scene_ui->size() > 512) return;
                    scene_ui->push_back({{"id", w.id.empty() ? world.entityName(e) : w.id},
                                         {"explicit_id", !w.id.empty()},
                                         {"entity_id", e.id}, {"kind", ECS::uiWidgetKindName(w.kind)},
                                         {"layout", world.hasComponent<ECS::UILayoutComponent>(e)}});
                });
            }
#if GENESIS_MOBILE_PROFILE
            const auto tick_start = Profile::Clock::now();
#endif
            // Run 1 boot frame so scripts execute start() and physics syncs initial bodies
            if (!tickOnce() && engine->device() && engine->device()->deviceLost())
            {
                error_out = "Rendering device lost during boot frame";
                return false;
            }
#if GENESIS_MOBILE_PROFILE
            first_tick_ms = Profile::elapsed(tick_start);
#endif
            Json dummy;
            std::string bridge_err;
            invokePlaytestBridge(*engine, "setSeed", Json(seed), dummy, bridge_err);
            return true;
        }

        bool loadInitialContent(std::string &error_out)
        {
            if (!engine) return false;
#ifndef GENESIS_SKIP_BUILTIN
            builtin_mode = BuiltinMode::None;
            builtin_cb.reset();
#endif
            resetRenderStateForScene();

            if (!package_path.empty())
            {
#if GENESIS_MOBILE_PROFILE
                const auto package_start = Profile::Clock::now();
#endif
                AssetPackagePtr pkg = engine->loadAssetPackage(package_path, &error_out);
#if GENESIS_MOBILE_PROFILE
                package_ms = Profile::elapsed(package_start);
#endif
                if (!pkg) return false;

#ifndef GENESIS_SKIP_BUILTIN
                // Support genesis.builtin_game descriptor packages (Flappy Bird / Gomoku)
                GamePackage::Descriptor game_desc;
                std::string game_err;
                GamePackage::loadDescriptor(*pkg, game_desc, game_err);
                if (!game_err.empty())
                {
                    error_out = "built-in game package invalid: " + game_err;
                    return false;
                }
                if (game_desc.type != GamePackage::Type::Unknown)
                {
                    auto &rs = engine->render().settings();
                    rs.show_skybox = false;
                    rs.use_ibl = false;
                    rs.ambient_intensity = 0.0f;
                    builtin_cb = std::make_shared<Render::CommandBuffer>("builtin_game_overlay");
                    engine->render().addCommandBuffer(Render::CameraEvent::Overlay, builtin_cb);
                    if (game_desc.type == GamePackage::Type::FlappyBird)
                    {
                        flappy = Demo::FlappyBirdGame();
                        if (!Demo::configureFlappyFromPackage(flappy, game_desc, error_out)) return false;
                        builtin_mode = BuiltinMode::FlappyBird;
                    }
                    else if (game_desc.type == GamePackage::Type::Gomoku)
                    {
                        gomoku = Demo::GomokuGame();
                        if (!Demo::configureGomokuFromPackage(gomoku, game_desc, error_out)) return false;
                        builtin_mode = BuiltinMode::Gomoku;
                    }
                    builtin_timer.tick();
                    stepBuiltinGame(0.0f);
                    GEN_LOG_INFO("[Player] loaded built-in game '%s' (%s)",
                                 game_desc.name.c_str(), GamePackage::typeName(game_desc.type));
                    return true;
                }

#endif
                std::string entry;
                try
                {
                    Json mj = Json::parse(pkg->manifestJson());
                    entry = mj.value("scene", mj.value("entry_scene", std::string()));
                    if (entry.empty())
                    {
                        const std::string cand = mj.value("entry", std::string());
                        if (cand.size() > 11 && cand.rfind(".scene.json") == cand.size() - 11)
                            entry = cand;
                    }
                }
                catch (...)
                {
                }
                if (entry.empty())
                {
                    for (const auto &e : pkg->entries())
                    {
                        if (e.path.rfind("scenes/", 0) == 0 && e.path.size() > 11 &&
                            e.path.rfind(".scene.json") == e.path.size() - 11)
                        {
                            entry = e.path;
                            break;
                        }
                    }
                }
                if (entry.empty())
                {
                    error_out = "asset package has no entry scene";
                    return false;
                }
                const std::string root = engine->packageRoot();
                const std::string mf_path = ResourceIO::joinPath(root, "genesis.project.json");
                if (ResourceIO::fileExists(mf_path))
                {
                    Game::ProjectManifest pm;
                    if (Game::ProjectManifest::loadFromFile(mf_path, pm))
                    {
                        engine->setQuitOnEscape(!bindsEscape(pm));
                        if (engine->hasStorage())
                        {
                            const std::string ns = pm.storage_namespace.empty() ? pm.name : pm.storage_namespace;
#if defined(__EMSCRIPTEN__)
                            engine->storage().configure("/saves", ns);
#elif defined(GENESIS_MOBILE)
                            // Saves outlive a cache rebuild or package update.
                            engine->storage().configure(asset_root, ns);
#else
                            engine->storage().configure(root, ns);
#endif
                        }
                    }
                }
                Scene::LoadResult lr = Scene::loadFromFile(*engine, ResourceIO::joinPath(root, entry), root);
                if (!lr.ok) { error_out = lr.error; return false; }
                return true;
            }
            if (!scene_path.empty())
            {
                std::string resolved = scene_path;
                if (!ResourceIO::fileExists(resolved))
                    resolved = ResourceIO::joinPath(asset_root, scene_path);
                Scene::LoadResult lr = Scene::loadFromFile(*engine, resolved, asset_root);
                if (!lr.ok) { error_out = lr.error; return false; }
                return true;
            }
            error_out = "open requires one of: project, scene, or package";
            return false;
        }

        bool reset(uint32_t new_seed, std::string &error_out)
        {
            if (!engine) { error_out = "no active session"; return false; }
            seed = new_seed;
            if (engine->hasScript() || engine->hasJS())
            {
                engine->world().each<ECS::ScriptComponent>([this](ECS::Entity, ECS::ScriptComponent &sc)
                                                           {
                    if (engine->hasScript() && sc.language == ECS::ScriptLanguage::Lua)
                        engine->script().unloadComponentScript(sc);
                    if (engine->hasJS() && sc.language == ECS::ScriptLanguage::JavaScript)
                        engine->js().unloadComponentScript(sc);
                });
                if (engine->hasScript()) engine->script().clearModuleCache();
                if (engine->hasJS()) engine->js().clearModuleCache();
            }
            if (engine->hasAudio()) engine->audio().stopAll();
            engine->world().clear();
            if (engine->hasGameUI()) engine->gameUI().clear();
            engine->render().clearCommandBuffers();
            engine->render().clearDebugLines();
            engine->clearScriptErrors();
            engine->multiplayer().close();
            if (!loadInitialContent(error_out) || !startNetwork(error_out)) return false;
            tickOnce();
            Json dummy;
            std::string bridge_err;
            invokePlaytestBridge(*engine, "setSeed", Json(seed), dummy, bridge_err);
            return true;
        }

        // Playtest only. Check the animation system's submitted image, not
        // just the presence of a texture path in the scene. No GPU readback.
        Json screenSprites()
        {
            Json sprites = Json::array();
            if (!engine->hasAnimation()) return sprites;
            auto &world = engine->world();
            const float w = float(engine->render().logicalWidth());
            const float h = float(engine->render().logicalHeight());
            world.each<ECS::SpriteAnimationComponent>([&](ECS::Entity entity, ECS::SpriteAnimationComponent &sp)
            {
                if (!sp.screen_space || !sp.visible || !sp.tree_visible || sprites.size() >= 256) return;
                const auto &source = sp.sequence.empty() ? sp.texture : sp.sequence;
                if (source.empty()) return;
                Json item = {{"id", entity.id}, {"asset", std::filesystem::path(source).filename().string()},
                             {"frame", sp.frame}, {"status", "not_submitted"}};
                Animation::AnimationSystem::MediaPreview image;
                if (!std::isfinite(sp.size) || sp.size <= 0)
                    item["status"] = "invalid_size";
                else if (engine->animation().mediaPreview(world, entity, image, false) && image.aspect > 0)
                {
                    const float x = sp.screen_position.x, y = sp.screen_position.y;
                    const float width = sp.size, height = width / image.aspect;
                    const float angle = sp.rotation_degrees * (3.14159265f / 180.f);
                    const float c = std::abs(std::cos(angle)), s = std::abs(std::sin(angle));
                    const float half_w = (width * c + height * s) * .5f;
                    const float half_h = (width * s + height * c) * .5f;
                    const float cx = x + width * .5f, cy = y + height * .5f;
                    const bool intersects = cx + half_w > 0 && cy + half_h > 0 && cx - half_w < w && cy - half_h < h;
                    item["status"] = sp.tint.a <= 0 ? "transparent" : intersects ? "submitted" : "offscreen";
                    item["rect"] = {x, y, width, height};
                    item["rotation"] = sp.rotation_degrees;
                    item["uv"] = {image.uv0.x, image.uv0.y, image.uv1.x, image.uv1.y};
                    item["tint"] = {sp.tint.r, sp.tint.g, sp.tint.b, sp.tint.a};
                }
                sprites.push_back(std::move(item));
            });
            return sprites;
        }

        // Capture-only diagnostic. Use the actual gathered bounds (including
        // animation), not authoring transforms or an arbitrary list of entities.
        Json modelsInView(const Json &requested, uint32_t width, uint32_t height, Json &rects)
        {
            Json found = Json::array();
            if (!requested.is_object() || requested.size() > 8) return found;
            auto &render = engine->render();
            const auto &vp = render.camera().view_projection;
            const auto frustum = Math::Frustum::fromViewProjection(vp);
            render.visitMainViewBounds([&](ECS::Entity e, const Math::AABB &bounds)
            {
                if (found.size() == requested.size() || !bounds.valid || !frustum.intersectsAABB(bounds)) return;
                const auto *mesh = engine->world().getComponent<ECS::MeshComponent>(e);
                if (!mesh || !mesh->model || !mesh->visible || mesh->source_kind != "model") return;
                const auto &source = mesh->source_path;
                const auto &loaded = mesh->model->source_path;
                auto it = requested.find(source.compare(0, 2, "./") == 0 ? source.substr(2) : source);
                if (it == requested.end() || !it->is_string()) return;
                const auto &path = it.key();
                const auto &anchor = it->get_ref<const std::string &>();
                if (path.size() > 64 || path.compare(0, 7, "models/") ||
                    std::find(found.begin(), found.end(), path) != found.end()) return;
                // SceneLoader retains the requested name even on fallback.
                if (loaded.size() < path.size()) return;
                const auto offset = loaded.size() - path.size();
                if ((offset && loaded[offset - 1] != '/') || loaded.compare(offset, path.size(), path)) return;
                if (!anchor.empty())
                {
                    const auto parent = engine->world().parentOf(e);
                    if (!parent.valid() || engine->world().entityName(parent) != anchor) return;
                }
                Math::AABB projected;
                for (int i = 0; i < 8; ++i)
                {
                    const auto &lo = bounds.minPoint, &hi = bounds.maxPoint;
                    const auto clip = vp * Math::Vec4(i & 1 ? hi.x : lo.x, i & 2 ? hi.y : lo.y,
                                                      i & 4 ? hi.z : lo.z, 1.f);
                    if (clip.w <= 1e-5f) continue;
                    const float x = clip.x / clip.w, y = clip.y / clip.w;
                    if (std::isfinite(x) && std::isfinite(y))
                        projected.expand(Math::Vec3(std::clamp(x, -1.f, 1.f), std::clamp(y, -1.f, 1.f), 0.f));
                }
                if (projected.valid && projected.size().x * width >= 8 && projected.size().y * height >= 8)
                {
                    found.push_back(path); // at least 4x4 px in the clipped NDC rectangle
                    // Top-left origin. This locates a candidate, not proof of unoccluded pixels.
                    rects[path] = {std::lround((1.f + projected.minPoint.x) * width * .5f),
                                   std::lround((1.f - projected.maxPoint.y) * height * .5f),
                                   std::lround((1.f + projected.maxPoint.x) * width * .5f),
                                   std::lround((1.f - projected.minPoint.y) * height * .5f)};
                }
            });
            return found;
        }

        // Batch only. Sample ordinary Player ticks, keeping each submission's own
        // asynchronous GPU result. No screenshots, IPC or waitIdle inside the sample loop.
        Json profileFrames(const Json &params)
        {
            auto fail = [](const char *reason) { return Json{{"ok", false}, {"error", reason}}; };
            if (!engine || !headless || !(fixed_dt > 0) || engine->multiplayer().active())
                return fail("profile requires an offline, headless, fixed-step session");
            auto count = [&](const char *key, int fallback) {
                if (!params.contains(key)) return fallback;
                const auto &n = params.at(key);
                return n.is_number_integer() && n >= 0 && n <= 600 ? n.get<int>() : -1;
            };
            const int warmup = count("warmup", 30), samples = count("samples", 90);
            if (warmup < 0 || samples < 5) return fail("Expected warmup 0..600 and samples 5..600");
            for (int i = 0; i < warmup; ++i)
                if (!tickOnce()) return fail("Player stopped during warmup");

            struct Sample
            {
                std::shared_ptr<Profile::Frame> frame;
                unsigned draws, triangles, width, height;
                uint64_t gpu_texture_bytes;
                Render::PostStats post;
                Render::PipelineCounts pipelines;
            };
            std::vector<Sample> frames;
            frames.reserve(samples);
            engine->device()->waitIdle();
            const auto start = Profile::Clock::now();
            for (int i = 0; i < samples; ++i)
            {
                auto f = std::make_shared<Profile::Frame>();
                Profile::Capture capture(f);
                if (!tickOnce()) return fail("Player stopped while profiling");
                capture.finish();
                if (!f->index || (!frames.empty() && f->index <= frames.back().frame->index))
                    return fail("Incomplete frame submission");
                const auto &stats = engine->render().stats();
                frames.push_back({std::move(f), stats.draw_calls, stats.triangles, stats.scene_width,
                                  stats.scene_height, engine->render().scene().textures().gpuBytes(), stats.post,
                                  engine->render().pipelineWarmup().last});
            }
            engine->device()->waitIdle();
            const double elapsed = Profile::elapsed(start);
            Profile::flushTraceResults();
            Json peak_rss = nullptr;
#if !defined(__EMSCRIPTEN__) && !defined(GENESIS_MOBILE) && (defined(__APPLE__) || defined(__linux__))
            struct rusage usage{};
            if (getrusage(RUSAGE_SELF, &usage) == 0 && usage.ru_maxrss > 0)
            {
#if defined(__APPLE__)
                peak_rss = usage.ru_maxrss;
#else
                peak_rss = uint64_t(usage.ru_maxrss) * 1024;
#endif
            }
#endif
            Json rows = Json::array();
            for (const auto &s : frames)
            {
                const auto &f = *s.frame;
                const auto *gpu = f.result();
                const auto &cpu = f.counters;
                rows.push_back({{"index", f.index}, {"wall_ms", f.wall_ms},
                    {"update_ms", cpu[Profile::Update].ms}, {"render_ms", cpu[Profile::Render].ms},
                    {"gpu_ms", gpu && gpu->ms >= 0 ? Json(gpu->ms) : Json(nullptr)},
                    {"gpu_source", f.gpu_note}, {"draw_calls", s.draws}, {"triangles", s.triangles},
                    {"pipeline_created", s.pipelines.created}, {"pipeline_hits", s.pipelines.hits},
                    {"pipeline_failed", s.pipelines.failed}, {"pipeline_create_ms", s.pipelines.create_ms},
                    {"post_draws", s.post.draws}, {"post_write_bytes", s.post.write_bytes},
                    {"post_targets", s.post.targets}, {"post_target_bytes", s.post.target_bytes},
                    {"capture_bytes", s.post.capture_bytes}, {"post_output", s.post.output},
                    {"scene_size", {s.width, s.height}}, {"gpu_texture_bytes", s.gpu_texture_bytes}});
            }
            const auto cpu_bytes = engine->hasAssets() ? engine->assets().cpuTextureCacheBytes() +
                engine->assets().cpuModelCacheBytes() : 0;
            return {{"ok", true}, {"frames", std::move(rows)}, {"elapsed_ms", elapsed}, {"peak_rss_bytes", peak_rss},
                    {"device", engine->device()->info().device_name}, {"cpu_asset_bytes", cpu_bytes},
                    {"pipeline", engine->render().stats().effective_pipeline}, {"pipelines", pipelineReport()}, {"quality", qualityReport()},
                    {"dynamic_resolution", engine->render().settings().dynamic_resolution}};
        }

        Json qualityReport() const
        {
            const auto &rs = engine->render();
            const auto &d = rs.qualityDevice();
            const auto &s = rs.stats();
            const auto &q = s.quality;
            return {{"scene", Render::tierName(rs.settings().effect_tier)}, {"requested", Render::tierName(q.requested)},
                    {"effective", Render::tierName(q.effective)}, {"reason", q.reason},
                    {"ram_mib", d.ram_mib}, {"max_texture", d.max_texture}, {"compute", d.compute},
                    {"gpu_particle_emitters", s.gpu_particle_emitters}, {"gpu_particles", s.gpu_particles},
                    {"particle_dispatches", s.particle_dispatches}, {"particle_upload_bytes", s.particle_upload_bytes},
                    {"particle_fallbacks", s.particle_fallbacks},
                    {"mesh_particles", s.mesh_particles}, {"particle_mesh_draws", s.particle_mesh_draws},
                    {"particle_mesh_fallbacks", s.particle_mesh_fallbacks}, {"soft_particles", s.soft_particles},
                    {"particle_depth_passes", s.particle_depth_passes}, {"particle_depth_fallbacks", s.particle_depth_fallbacks},
                    {"surface_layer_draws", s.surface_layer_draws}, {"surface_layer_shadow_draws", s.surface_layer_shadow_draws},
                    {"surface_fx_draws", s.surface_fx_draws}, {"surface_fx_depth_passes", s.surface_fx_depth_passes},
                    {"surface_fx_fallbacks", s.surface_fx_fallbacks}, {"background_captures", s.background_captures},
                    {"transparent_draws", s.overdraw.transparent_draws},
                    {"overdraw_raw_fill", s.overdraw.raw_fill_ratio},
                    {"overdraw_effective_fill", s.overdraw.effective_fill_ratio},
                    {"overdraw_max_layers", s.overdraw.max_layers},
                    {"overdraw_hot_tiles_pct", s.overdraw.hot_tiles_pct},
                    {"overdraw_culled_occluded", s.overdraw.culled_occluded},
                    {"overdraw_culled_budget", s.overdraw.culled_budget},
                    {"overdraw_culled_near_size", s.overdraw.culled_near_size},
                    {"overdraw_culled_subpixel", s.overdraw.culled_subpixel},
                    {"overdraw_culled_frustum", s.overdraw.culled_frustum},
                    {"overdraw_depth_splits", s.overdraw.depth_pass_splits},
                    {"overdraw_additive_merged", s.overdraw.additive_merged},
                    {"overdraw_tight_particles", s.overdraw.tight_cutout_particles},
                    {"overdraw_half_res_particles", s.overdraw.half_res_particles},
                    {"overdraw_half_res_passes", s.overdraw.half_res_passes},
                    {"overdraw_half_res_active", s.overdraw.half_res_active},
                    {"overdraw_heatmap_active", s.overdraw.heatmap_active},
                    {"shadow_atlas", s.shadow_atlas}, {"cascades", s.shadow_cascades},
                    {"reflection_steps", s.reflection_steps}, {"volume_steps", s.volume_steps},
                    {"probe_budget", std::min(rs.settings().probe_budget, q.limits.probes_per_frame)},
                    {"probes_updated", s.atmosphere.updated}};
        }

        Json pipelineReport() const
        {
            const auto &w = engine->render().pipelineWarmup();
            auto counts = [](const Render::PipelineCounts &c)
            {
                return Json{{"created", c.created}, {"hits", c.hits}, {"failed", c.failed}, {"create_ms", c.create_ms}};
            };
            return {{"requested", w.requested}, {"limited", w.limited}, {"elapsed_ms", w.elapsed_ms},
                    {"warmup", counts(w.warm)}, {"first", w.first_ready ? counts(w.first) : Json(nullptr)},
                    {"last", counts(w.last)}};
        }

        Json buildInspectJson()
        {
            Json out;
            out["ok"] = true;
            out["frame"] = engine->frameCount();
            out["fps"] = engine->fps();
            out["backend"] = RHI::backendTypeName(engine->device()->backend());
            out["width"] = engine->render().width();
            out["height"] = engine->render().height();
            out["logical_size"] = {engine->render().logicalWidth(), engine->render().logicalHeight()};
            out["entity_count"] = engine->world().entityCount();
            out["pipelines"] = pipelineReport();
            out["quality"] = qualityReport();
            const auto &net = engine->multiplayer().status();
            out["multiplayer"] = {{"role", Net::roleName(net.role)}, {"connected", net.connected},
                                  {"local_port", net.local_port}, {"objects", net.objects}, {"age_ms", net.age_ms},
                                  {"sent", net.sent}, {"received", net.received}, {"rejected", net.rejected},
                                  {"message", net.message}};
            out["physics_bodies"] = engine->hasPhysics() ? engine->physics().bodyCount() : 0;
            out["physics_contacts"] = engine->hasPhysics() ? engine->physics().contactCount() : 0;
            out["active_voices"] = engine->hasAudio() ? engine->audio().activeVoiceCount() : 0;
            out["last_scene_error"] = engine->lastSceneError();
            out["script_errors"] = engine->collectScriptErrors();
            const auto *font = engine->render().font();
            out["font_ready"] = font != nullptr;
            out["missing_glyphs"] = font ? font->missingGlyphCount() : 0;
            out["screen_sprites"] = screenSprites();
            if (const auto *c = Vision::VisionSystem::requested(engine->world()))
                out["vision"] = {{"status", c->status}, {"live", c->live}, {"frame", c->frame_id},
                                 {"width", c->frame_width}, {"height", c->frame_height}};
            Json widgets_arr = Json::array();
            if (engine->hasGameUI())
            {
                try
                {
                    widgets_arr = Json::parse(engine->gameUI().widgetsJson());
                }
                catch (...)
                {
                }
            }
            for (const Game::UISnapshotWidget &w : Game::collectUIWidgets(engine->world()))
            {
                Json item = {
                    {"entity_id", w.entity_id},
                    {"id", w.id},
                    {"kind", w.kind},
                    {"label", w.label},
                    {"x", w.x},
                    {"y", w.y},
                    {"w", w.w},
                    {"h", w.h},
                    {"hovered", w.hovered},
                    {"clicked", w.clicked},
                    {"changed", w.changed},
                    {"submitted", w.submitted},
                    {"checked", w.checked},
                    {"focused", w.focused},
                    {"value", w.value},
                    {"min_value", w.min_value},
                    {"max_value", w.max_value},
                    {"text", w.text},
                };
                if (w.kind == "image")
                {
                    const ECS::Entity entity{w.entity_id};
                    const auto *image = engine->world().getComponent<ECS::UIWidgetComponent>(entity);
                    const auto *layout = engine->world().getComponent<ECS::UILayoutComponent>(entity);
                    if (image && layout)
                    {
                        item["asset"] = std::filesystem::path(image->texture).filename().string();
                        const auto &r = layout->rect;
                        item["image_rect"] = {r.x, r.y, r.z, r.w};
                        item["preserve_aspect"] = image->preserve_aspect;
                        item["uv"] = {image->uv_min.x, image->uv_min.y, image->uv_max.x, image->uv_max.y};
                        item["tint"] = {image->text_color.r, image->text_color.g, image->text_color.b, image->text_color.a};
                    }
                }
                if (w.scrollable)
                {
                    item["scrollable"] = true;
                    item["scroll_y"] = w.scroll_y;
                    item["content_height"] = w.content_height;
                }
                widgets_arr.push_back(std::move(item));
            }
            out["ui_widgets"] = std::move(widgets_arr);

            Json ents = Json::array();
            const auto all_ents = engine->world().entities();
            const size_t cap = std::min<size_t>(all_ents.size(), 64);
            for (size_t i = 0; i < cap; ++i)
            {
                ECS::Entity e = all_ents[i];
                Json ej;
                ej["id"] = e.id;
                ej["name"] = engine->world().entityName(e);
                if (const auto *tr = engine->world().getComponent<ECS::TransformComponent>(e))
                    ej["pos"] = Json::array({tr->position.x, tr->position.y, tr->position.z});
                ents.push_back(std::move(ej));
            }
            out["entities"] = std::move(ents);

            Json snap = nullptr;
            std::string bridge_err;
            if (invokePlaytestBridge(*engine, "snapshot", nullptr, snap, bridge_err))
            {
                if (!bridge_err.empty()) out["snapshot_error"] = bridge_err;
                else out["snapshot"] = std::move(snap);
            }
            return out;
        }

        // Unmirrored normalized detector output, not a cursor or a gameplay
        // command. Only the headless IPC test harness may inject samples.
        bool replayFace(const Json &a)
        {
            if (!headless || !Vision::VisionSystem::requested(engine->world())) return false;
            if (!a.contains("tracked") || !a["tracked"].is_boolean()) return false;
            Vision::VisionResult result;
            if (a["tracked"].get<bool>())
            {
                for (const char *key : {"x", "y", "pucker"})
                    if (!a.contains(key) || !a[key].is_number() || a[key] < 0 || a[key] > 1) return false;
                auto &face = result.faces.emplace_back();
                result.has_face = face.valid = face.mouth_observed = true;
                face.presence = 1;
                face.mouth_center = {a["x"].get<float>(), a["y"].get<float>()};
                face.blendshapes.resize(Vision::kBlendshapeCount);
                face.blendshapes[Vision::kBlendshapeMouthPucker] = a["pucker"].get<float>();
            }
            // An asymmetric calibration chart makes an incorrect mirror or
            // missing background detectable without recording anyone.
            Vision::CameraFrame chart;
            chart.width = 160;
            chart.height = 90;
            chart.rgba.resize(chart.width * chart.height * 4, 255);
            for (unsigned y = 0; y < chart.height; ++y)
                for (unsigned x = 0; x < chart.width; ++x)
                {
                    auto *px = &chart.rgba[4 * (y * chart.width + x)];
                    px[0] = 196 - x;
                    px[1] = 40 + y;
                    px[2] = 58 + x;
                }
            if (a.contains("frames") && !a["frames"].is_number_integer()) return false;
            const int frames = a.value("frames", 1);
            if (frames <= 0 || frames > 600) return false;
            for (int i = 0; i < frames; ++i)
                if (!engine->vision().submitReplay(chart, result) || !engine->tick()) return false;
            return true;
        }

        Json executeActions(const Json &actions)
        {
            Json out;
            if (!engine) return Json{{"ok", false}, {"error", "no active session"}};
            if (!actions.is_array()) return Json{{"ok", false}, {"error", "actions must be an array"}};

            Json bridge_results = Json::array();
            for (const Json &a : actions)
            {
                if (!a.is_object()) continue;
                const std::string type = a.value("type", std::string());
                if (type == "vision_face")
                {
                    if (!replayFace(a)) return Json{{"ok", false}, {"error", "Invalid headless vision_face sample"}};
                }
                else if (type == "touch_down" || type == "touch_move" || type == "touch_up")
                {
                    if (!headless || !engine->input().touchEnabled() || !a.contains("finger") ||
                        !a["finger"].is_number_integer() || !a.contains("x") || !a["x"].is_number() ||
                        !a.contains("y") || !a["y"].is_number())
                        return Json{{"ok", false}, {"error", "Use headless touch mode and supply finger, x, y"}};
                    SDL_Event event{};
                    event.type = type == "touch_down" ? SDL_FINGERDOWN : type == "touch_move" ? SDL_FINGERMOTION : SDL_FINGERUP;
                    event.tfinger.touchId = 1;
                    event.tfinger.fingerId = a["finger"].get<SDL_FingerID>();
                    event.tfinger.x = a["x"].get<float>() / engine->render().logicalWidth();
                    event.tfinger.y = a["y"].get<float>() / engine->render().logicalHeight();
                    if (!(event.tfinger.x >= 0 && event.tfinger.x <= 1 && event.tfinger.y >= 0 && event.tfinger.y <= 1) ||
                        SDL_PushEvent(&event) != 1 || !engine->tick())
                        return Json{{"ok", false}, {"error", "Invalid or undelivered touch event"}};
                }
                else if (type == "press")
                {
                    const SDL_Scancode sc = parseScancode(a.value("key", std::string()));
                    int hold_frames = std::max(1, a.value("frames", 2));
                    if (a.contains("duration_ms") && fixed_dt > 0.0f)
                        hold_frames = std::max(1, (int)std::ceil((a["duration_ms"].get<double>() / 1000.0) / fixed_dt));
                    if (sc != SDL_SCANCODE_UNKNOWN)
                    {
                        engine->input().injectKey(sc, true);
                        for (int f = 0; f < hold_frames; ++f) engine->tick();
                        engine->input().injectKey(sc, false);
                        engine->tick();
                    }
                }
                else if (type == "key_down")
                {
                    const SDL_Scancode sc = parseScancode(a.value("key", std::string()));
                    if (sc != SDL_SCANCODE_UNKNOWN) engine->input().injectKey(sc, true);
                    engine->tick();
                }
                else if (type == "key_up")
                {
                    const SDL_Scancode sc = parseScancode(a.value("key", std::string()));
                    if (sc != SDL_SCANCODE_UNKNOWN) engine->input().injectKey(sc, false);
                    engine->tick();
                }
                else if (type == "move")
                {
                    engine->input().injectMouseMove(a.value("x", 0.0f), a.value("y", 0.0f));
                    engine->tick();
                }
                else if (type == "click" || type == "drag")
                {
                    const bool drag = type == "drag";
                    if (drag && (!a.contains("x") || !a.contains("y") || !a.contains("to_x") || !a.contains("to_y")))
                        return Json{{"ok", false}, {"error", "drag needs x, y, to_x and to_y"}};
                    const float x = a.value("x", 0.0f);
                    const float y = a.value("y", 0.0f);
                    const float end_x = drag ? a.at("to_x").get<float>() : x;
                    const float end_y = drag ? a.at("to_y").get<float>() : y;
                    const int btn = a.value("button", 0);
                    const int hold_frames = std::max(1, a.value("frames", drag ? 6 : 1));
                    if (drag && (hold_frames < 2 || hold_frames > 180 || btn < 0 || btn > 2))
                        return Json{{"ok", false}, {"error", "drag needs 2..180 frames and button 0..2"}};
                    engine->input().injectMouseButton(btn, true, x, y);
                    engine->tick();
                    for (int f = 1; f < hold_frames; ++f)
                    {
                        // Both endpoints must be sampled while held. Release gets its own tick.
                        if (drag)
                        {
                            const float t = float(f) / float(hold_frames - 1);
                            engine->input().injectMouseMove(x + (end_x - x) * t, y + (end_y - y) * t);
                        }
                        engine->tick();
                    }
                    engine->input().injectMouseButton(btn, false, end_x, end_y);
                    engine->tick();
                }
                else if (type == "click_button")
                {
                    const std::string target_id = a.value("id", std::string());
                    const std::string target_label = a.value("label", std::string());
                    bool matched = false;
                    if (engine->hasGameUI())
                    {
                        for (const Game::UiWidgetInfo &w : engine->gameUI().widgets())
                        {
                            if (w.kind != "button") continue;
                            if ((!target_id.empty() && w.id == target_id) ||
                                (!target_label.empty() && w.label == target_label))
                            {
                                const float cx = w.x + w.w * 0.5f;
                                const float cy = w.y + w.h * 0.5f;
                                engine->input().injectMouseMove(cx, cy);
                                engine->input().injectMouseButton(0, true, cx, cy);
                                engine->tick();
                                engine->input().injectMouseButton(0, false, cx, cy);
                                engine->tick();
                                matched = true;
                                break;
                            }
                        }
                    }
                    if (!matched)
                    {
                        for (const Game::UISnapshotWidget &w : Game::collectUIWidgets(engine->world()))
                        {
                            if (w.kind != "button" && w.kind != "toggle" && w.kind != "text_input" && w.kind != "slider")
                                continue;
                            if ((!target_id.empty() && w.id == target_id) ||
                                (!target_label.empty() && w.label == target_label))
                            {
                                const float cx = w.x + w.w * 0.5f;
                                const float cy = w.y + w.h * 0.5f;
                                engine->input().injectMouseMove(cx, cy);
                                engine->input().injectMouseButton(0, true, cx, cy);
                                engine->tick();
                                engine->input().injectMouseButton(0, false, cx, cy);
                                engine->tick();
                                matched = true;
                                break;
                            }
                        }
                    }
                    if (!matched)
                        return Json{{"ok", false}, {"error", "click_button target not found: " +
                                                             (!target_id.empty() ? target_id : target_label)}};
                }
                else if (type == "wheel")
                {
                    engine->input().injectWheel(a.value("delta", 0.0f));
                    engine->tick();
                }
                else if (type == "text")
                {
                    engine->input().injectText(a.value("text", std::string()));
                    engine->tick();
                }
                else if (type == "wait")
                {
                    int frames = a.value("frames", 0);
                    if (frames <= 0 && a.contains("ms") && fixed_dt > 0.0f)
                        frames = std::max(1, (int)std::ceil((a["ms"].get<double>() / 1000.0) / fixed_dt));
                    frames = std::clamp(frames > 0 ? frames : 1, 1, 600);
                    for (int f = 0; f < frames; ++f) engine->tick();
                }
                else if (type == "bridge")
                {
                    const std::string method = a.value("method", std::string());
                    Json val = a.contains("value") ? a["value"] : Json(nullptr);
                    Json res = nullptr;
                    std::string berr;
                    bool found = invokePlaytestBridge(*engine, method, val, res, berr);
                    bridge_results.push_back(Json{
                        {"method", method},
                        {"invoked", found},
                        {"result", res},
                        {"error", berr},
                    });
                }
            }

            out["ok"] = true;
            out["frame"] = engine->frameCount();
            out["script_errors"] = engine->collectScriptErrors();
            if (!bridge_results.empty()) out["bridge_results"] = std::move(bridge_results);
            return out;
        }
    };

    int runPlaytestIpc(RHI::BackendType default_be, const NetOptions &network, const Json &defaults)
    {
        Logger::instance().setForceStderr(true);
        Logger::instance().setColorOutput(false);

        PlayerSession session;
        session.backend = default_be;
        session.network = network;

        std::string line;
        while (std::getline(std::cin, line))
        {
            if (line.empty()) continue;
            Json req;
            try
            {
                req = Json::parse(line);
            }
            catch (const std::exception &ex)
            {
                Json err{{"ok", false}, {"error", std::string("invalid JSON: ") + ex.what()}};
                std::cout << err.dump() << "\n" << std::flush;
                continue;
            }

            const Json id = req.contains("id") ? req["id"] : Json(nullptr);
            const std::string op = req.value("op", req.value("operation", std::string()));
            const Json params = (req.contains("params") && req["params"].is_object()) ? req["params"] : req;
            Json resp;

            if (op == "open")
            {
                std::string err;
                Json scene_ui = Json::array();
                Json open = params;
                if (defaults.contains("tier") && !open.contains("tier")) open["tier"] = defaults["tier"];
                if (session.open(open, err, &scene_ui))
                {
                    resp = session.buildInspectJson();
                    resp["scene_ui"] = std::move(scene_ui);
                }
                else
                {
                    resp = Json{{"ok", false}, {"error", err}};
                }
            }
            else if (op == "act")
            {
                resp = session.executeActions(params.contains("actions") ? params["actions"] : Json::array());
            }
            else if (op == "inspect")
            {
                if (!session.engine) resp = Json{{"ok", false}, {"error", "no active session"}};
                else resp = session.buildInspectJson();
            }
            else if (op == "profile")
                resp = session.profileFrames(params);
            else if (op == "capture" || op == "captureFrame")
            {
                if (!session.engine)
                {
                    resp = Json{{"ok", false}, {"error", "no active session"}};
                }
                else
                {
                    if (op == "captureFrame")
                    {
                        const uint64_t target_frame = params.value("frame", (uint64_t)1);
                        uint64_t guard = 0;
                        while (session.engine->frameCount() < target_frame && guard < 10000)
                        {
                            session.engine->tick();
                            ++guard;
                        }
                    }
                    std::string out_path = params.value("path", std::string());
                    if (out_path.empty())
                    {
                        char buf[128];
                        std::snprintf(buf, sizeof(buf), "/tmp/genesis_playtest_frame_%u.png", ++session.capture_seq);
                        out_path = buf;
                    }
                    CaptureStats st = captureAndAnalyze(*session.engine, out_path);
                    resp = Json{
                        {"ok", st.ok},
                        {"path", st.saved_path},
                        {"width", st.width},
                        {"height", st.height},
                        {"frame", session.engine->frameCount()},
                        {"mean_luminance", st.mean_luminance},
                        {"non_black_ratio", st.non_black_ratio},
                        {"is_blank", st.is_blank},
                    };
                    if (st.ok && params.contains("model_assets"))
                    {
                        Json rects = Json::object();
                        resp["models_in_view"] = session.modelsInView(params["model_assets"], st.width, st.height, rects);
                        resp["model_rects"] = std::move(rects);
                    }
                }
            }
            else if (op == "reset")
            {
                std::string err;
                uint32_t new_seed = params.value("seed", session.seed);
                if (session.reset(new_seed, err)) resp = session.buildInspectJson();
                else resp = Json{{"ok", false}, {"error", err}};
            }
            else if (op == "close")
            {
                session.close();
                resp = Json{{"ok", true}};
                if (!id.is_null()) resp["id"] = id;
                std::cout << resp.dump() << "\n" << std::flush;
                break;
            }
            else
            {
                resp = Json{{"ok", false}, {"error", "unknown operation: " + op}};
            }

            if (!id.is_null()) resp["id"] = id;
            std::cout << resp.dump() << "\n" << std::flush;
        }

        session.close();
        return 0;
    }

    void printUsage(const char *argv0)
    {
        std::fprintf(stderr,
                     "Usage: %s [options]\n"
                     "  --dump-api-schema [file.json]        Export authoritative RTTI API schema JSON (no GPU)\n"
                     "  --playtest-ipc                       Run NDJSON playtest control server over stdin/stdout\n"
                     "  --project <dir|genesis.project.json> Load standardized Genesis game project\n"
                     "  --scene <file.scene.json>            Load standalone Schema v2 scene\n"
                     "  --package <file.gpkg>                Load packed Genesis game package\n"
                     "  --assets <dir>                       Override asset_root directory\n"
                     "  --tier <scene|auto|low|medium|high>    Default effect budget for inheriting scenes\n"
                     "  --backend <metal|gl|vulkan|webgpu>   Select rendering backend\n"
                     "  --net-host <IPv4:port>               Host one client on this interface (0 picks a port)\n"
                     "  --net-join <IPv4:port>               Join a trusted host on macOS/Linux desktop\n"
                     "  --headless                           Run without presenting a visible window\n"
                     "  --width <W> --height <H>             Viewport dimensions\n"
                     "  --frames <N>                         Run exactly N frames then exit (0 = interactive)\n"
                     "  --fixed-dt <sec>                     Deterministic fixed frame delta\n"
                     "  --screenshot <out.png>               Capture final frame to PNG\n",
                     argv0);
    }

#if defined(__EMSCRIPTEN__)
    //==================================================================
    // Generic WebGPU .gpkg Browser Player (zero-recompile publishing)
    //==================================================================
    PlayerSession *g_web_session = nullptr;
    bool g_web_has_content = false;
    std::string g_web_pending_pkg;
    bool g_web_loading_pkg = false;

    bool webLoadPackageInternal(const std::string &vfs_path, std::string &err_out)
    {
        if (!g_web_session || !g_web_session->engine)
        {
            err_out = "web player engine not initialized";
            return false;
        }
        Engine &eng = *g_web_session->engine;
        if (eng.device()) eng.device()->waitIdle();
        if (eng.hasAudio()) eng.audio().stopAll();
        if (eng.hasScript() || eng.hasJS())
        {
            eng.world().each<ECS::ScriptComponent>([&](ECS::Entity, ECS::ScriptComponent &sc) {
                if (eng.hasScript() && sc.language == ECS::ScriptLanguage::Lua)
                    eng.script().unloadComponentScript(sc);
                if (eng.hasJS() && sc.language == ECS::ScriptLanguage::JavaScript)
                    eng.js().unloadComponentScript(sc);
            });
            if (eng.hasScript()) eng.script().clearModuleCache();
            if (eng.hasJS()) eng.js().clearModuleCache();
        }
        eng.world().clear();
        if (eng.hasGameUI()) eng.gameUI().clear();
        eng.render().clearCommandBuffers();
        eng.render().clearDebugLines();
        eng.clearScriptErrors();

        g_web_session->package_path = vfs_path;
        g_web_session->scene_path.clear();
        if (!g_web_session->loadInitialContent(err_out))
        {
            g_web_has_content = false;
            return false;
        }
        g_web_has_content = true;
        EM_ASM({
            const p = window.__genesisPlayer;
            p.package = UTF8ToString($0);
            p.hasPackage = true;
            p.loading = false;
            p.error = window.__genesisError = null;
            document.title = document.getElementById('title').textContent;
            document.getElementById('drop-overlay').classList.add('hidden');
            document.getElementById('canvas').focus();
        }, vfs_path.c_str());
        return true;
    }

    void webPlayerFrame(void *)
    {
        if (!g_web_session || !g_web_session->engine)
        {
            emscripten_cancel_main_loop();
            return;
        }
        // Drain queued package hot-load inside the Emscripten main loop (Asyncify-safe!).
        if (!g_web_pending_pkg.empty() && !g_web_loading_pkg)
        {
            const std::string next_pkg = std::move(g_web_pending_pkg);
            g_web_pending_pkg.clear();
            g_web_loading_pkg = true;
            std::string err;
            const bool ok = webLoadPackageInternal(next_pkg, err);
            g_web_loading_pkg = false;
            if (!ok)
            {
                GEN_LOG_ERROR("[web_player] deferred load('%s') failed: %s", next_pkg.c_str(), err.c_str());
                EM_ASM({ window.recordFatal('Package error: ' + UTF8ToString($0)); }, err.c_str());
            }
        }
        const bool alive = g_web_session->tickOnce();
        if (!alive)
        {
            EM_ASM({ window.__genesisPlayer.alive = false; });
            emscripten_cancel_main_loop();
            return;
        }
        const unsigned long long n = g_web_session->engine->frameCount();
        const size_t errs = g_web_session->engine->collectScriptErrors().size();
        // No per-frame JS parsing, and inspect only on demand at a safe frame boundary.
        if (EM_ASM_INT({
            const p = window.__genesisPlayer;
            p.frames = $0;
            p.scriptErrorCount = $1;
            p.hasPackage = !!$2;
            if (p.hasPackage && !p.loading && !p.error && !p.presented) {
                p.presented = true;
                document.getElementById('loading').classList.add('hidden');
            }
            return p.inspectRequested && p.hasPackage && !p.loading ? 1 : 0;
        }, double(n), errs, int(g_web_has_content)))
        {
            const auto state = g_web_session->buildInspectJson().dump(-1, ' ', false, Json::error_handler_t::replace);
            EM_ASM({
                window.__genesisPlayer.inspection = JSON.parse(UTF8ToString($0));
                window.__genesisPlayer.inspectRequested = false;
            }, state.c_str());
        }
    }

    int runEmscriptenPlayer(Json open_params)
    {
        g_web_session = new PlayerSession();
        g_web_session->backend = RHI::BackendType::WebGPU;
        g_web_session->headless = false;
        g_web_session->width = open_params.value("width", 960u);
        g_web_session->height = open_params.value("height", 540u);
        g_web_session->asset_root = "/assets";
        g_web_session->fixed_dt = 0.0f;

        EngineConfig cfg;
        cfg.app_name = "Genesis WebGPU Player";
        cfg.asset_dir = "/assets";
        cfg.width = g_web_session->width;
        cfg.height = g_web_session->height;
        // SDL's resizable canvas adopts the CSS size, overriding the game's logical viewport.
        cfg.resizable = false;
        cfg.backend = RHI::BackendType::WebGPU;
        cfg.headless = false;
        cfg.enable_ui = false;
        cfg.enable_script = true;
        cfg.vsync = true;
        cfg.fixed_delta_time = 0.0f;
        if (ResourceIO::fileExists("/assets/fonts/DejaVuSans.ttf"))
            cfg.sdf_font_path = "/assets/fonts/DejaVuSans.ttf";

        g_web_session->engine = std::make_unique<Engine>();
        if (!g_web_session->engine->initialize(cfg))
        {
            EM_ASM({ window.recordFatal('WebGPU engine init failed'); });
            return 1;
        }

        std::string dev_name;
        if (auto *dev = g_web_session->engine->device()) dev_name = dev->info().device_name;
        EM_ASM({
            window.__genesisPlayer = ({ready:true, alive:true, frames:0, backend:'webgpu',
                device:UTF8ToString($0), hasPackage:false, package:null, error:null});
        }, dev_name.c_str());

        const std::string boot_pkg = open_params.value("package", std::string());
        if (!boot_pkg.empty() && ResourceIO::fileExists(boot_pkg))
        {
            std::string err;
            if (!webLoadPackageInternal(boot_pkg, err))
            {
                GEN_LOG_ERROR("[web_player] failed to load '%s': %s", boot_pkg.c_str(), err.c_str());
                EM_ASM({ window.recordFatal('Package error: ' + UTF8ToString($0)); }, err.c_str());
            }
        }
        else
        {
            EM_ASM({
                document.getElementById('loading').classList.add('hidden');
                document.getElementById('drop-overlay').classList.remove('hidden');
            });
        }

        emscripten_set_main_loop_arg(webPlayerFrame, nullptr, 0, 1);
        return 0;
    }
#endif // __EMSCRIPTEN__
} // namespace

#if defined(__EMSCRIPTEN__)
extern "C" EMSCRIPTEN_KEEPALIVE int genesis_web_load_package(const char *vfs_path)
{
    if (!vfs_path || !vfs_path[0]) return 0;
    // Queue for execution on the next requestAnimationFrame tick so Asyncify
    // (WebGPU waitIdle / IBL bake) never unwinds from inside a DOM event handler.
    g_web_pending_pkg = vfs_path;
    return 1;
}
#endif

int main(int argc, char **argv)
{
#if defined(GENESIS_MOBILE)
#if GENESIS_MOBILE_PROFILE
    const auto boot_start = Profile::Clock::now();
#endif
    std::string root, package;
#if defined(__ANDROID__)
    Logger::instance().setCallback([](LogLevel level, const char *message) {
        if (level >= LogLevel::Warn)
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "%s", message);
    });
#endif
    if (!Mobile::prepare(root, package))
    {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Cannot stage game package: %s", SDL_GetError());
        return 1;
    }
#if GENESIS_MOBILE_PROFILE
    const double stage_ms = Profile::elapsed(boot_start);
#endif
    PlayerSession session;
    session.backend = defaultBackend();
    std::string error;
    if (!Mobile::runStep([&] {
        return session.open(Json{{"asset_root", root}, {"package", package},
                                 {"headless", false}, {"fixed_dt", 0.f}}, error);
    }))
    {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Genesis startup failed: %s", error.c_str());
        return 1;
    }
    SDL_Log("Genesis ready: %s %ux%u", RHI::backendTypeName(session.backend),
            session.engine->render().width(), session.engine->render().height());
#if GENESIS_MOBILE_PROFILE
    Mobile::PlayerProfile::startup(*session.engine, boot_start, stage_ms, session.package_ms, session.first_tick_ms);
    Mobile::PlayerProfile profiler;
    auto step = [&] { return profiler.tick(*session.engine, [&] { return session.tickOnce(); }); };
#else
    auto step = [&] { return session.tickOnce(); };
#endif
    while (Mobile::runStep(step)) {}
    session.close();
    return 0;
#else
    bool dump_schema = false;
    std::string dump_path;
    bool playtest_ipc = false;
    NetOptions network;
    RHI::BackendType backend = defaultBackend();
    Json open_params = Json::object();
    open_params["headless"] = false;
    uint32_t max_frames = 0;
    std::string screenshot_path;

    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        auto next = [&](const char *fallback = "") -> std::string { return (i + 1 < argc) ? argv[++i] : fallback; };
        if (a == "--help" || a == "-h") { printUsage(argv[0]); return 0; }
        else if (a == "--dump-api-schema")
        {
            dump_schema = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') dump_path = argv[++i];
        }
        else if (a == "--playtest-ipc") playtest_ipc = true;
        else if (a == "--net-host" || a == "--net-join")
        {
            if (!network.parse(a == "--net-host" ? Net::Role::Host : Net::Role::Client, next()))
            {
                std::fprintf(stderr, "Use one of --net-host IPv4:port or --net-join IPv4:port\n");
                return 2;
            }
        }
        else if (a == "--project") open_params["project"] = next();
        else if (a == "--scene") open_params["scene"] = next();
        else if (a == "--package") open_params["package"] = next();
        else if (a == "--tier") open_params["tier"] = next();
        else if (a == "--assets") open_params["asset_root"] = next();
        else if (a == "--backend")
        {
            const std::string b = next();
            if (!parseBackend(b, backend))
            {
                std::fprintf(stderr, "Unknown backend: %s\n", b.c_str());
                return 2;
            }
            open_params["backend"] = b;
        }
        else if (a == "--headless") open_params["headless"] = true;
        else if (a == "--width") open_params["width"] = (uint32_t)std::stoul(next("1280"));
        else if (a == "--height") open_params["height"] = (uint32_t)std::stoul(next("720"));
        else if (a == "--frames") max_frames = (uint32_t)std::stoul(next("0"));
        else if (a == "--fixed-dt") open_params["fixed_dt"] = std::stof(next("0.0166667"));
        else if (a == "--screenshot") screenshot_path = next();
        else
        {
            std::fprintf(stderr, "Unknown argument: %s\n", a.c_str());
            printUsage(argv[0]);
            return 2;
        }
    }

    if (dump_schema)
    {
        Logger::instance().setForceStderr(true);
        const std::string payload = buildApiSchemaJson().dump(2) + "\n";
        if (!dump_path.empty())
        {
            std::error_code ec;
            const std::filesystem::path p(dump_path);
            if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
            std::ofstream ofs(dump_path, std::ios::binary | std::ios::trunc);
            if (!ofs)
            {
                std::fprintf(stderr, "Failed to write API schema to %s\n", dump_path.c_str());
                return 1;
            }
            ofs.write(payload.data(), (std::streamsize)payload.size());
        }
        else
        {
            std::cout << payload;
        }
        return 0;
    }

#if defined(__EMSCRIPTEN__)
    return runEmscriptenPlayer(open_params);
#endif

    if (playtest_ipc)
        return runPlaytestIpc(backend, network, open_params);

    PlayerSession session;
    session.backend = backend;
    session.network = network;
    if (!open_params.contains("fixed_dt") && !open_params.value("headless", false))
        open_params["fixed_dt"] = 0.0f;

    std::string err;
    if (!session.open(open_params, err))
    {
        std::fprintf(stderr, "[genesis_player] open failed: %s\n", err.c_str());
        return 1;
    }

    if (max_frames > 0)
    {
        // session.open() already ticked 1 boot frame
        for (uint32_t f = 1; f < max_frames; ++f)
        {
            if (!session.tickOnce()) break;
        }
    }
    else if (!open_params.value("headless", false))
    {
        if (screenshot_path.empty()) session.requestCameraConsent();
        while (session.tickOnce()) {}
    }

    if (!screenshot_path.empty())
    {
        CaptureStats st = captureAndAnalyze(*session.engine, screenshot_path);
        if (!st.ok)
        {
            std::fprintf(stderr, "[genesis_player] failed to save screenshot to %s\n", screenshot_path.c_str());
            session.close();
            return 1;
        }
    }

    const auto errs = session.engine->collectScriptErrors();
    session.close();
    if (!errs.empty())
    {
        for (const std::string &e : errs) std::fprintf(stderr, "[script_error] %s\n", e.c_str());
        return 1;
    }
    return 0;
#endif
}
