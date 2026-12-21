/*
 * Genesis Render - lightweight immediate-mode in-game 2D UI canvas (`GameUI`)
 *
 * Separate from editor ImGui: renders game menus, HUD panels, clickable
 * buttons, textured icons, and progress bars through a lazily attached
 * RHI-neutral Overlay CommandBuffer (pixel-identical on OpenGL, Vulkan, Metal,
 * and WebGPU).
 *
 * Zero overhead when unused: no CommandBuffer is allocated or attached until a
 * script calls `game_ui:begin()`. Records widget bounding boxes each frame so
 * automated Playtest (`genesis_player --playtest-ipc`) can inspect and click
 * buttons semantically by id or label.
 */
#ifndef __GENESIS_GAME_UI_HPP__
#define __GENESIS_GAME_UI_HPP__

#include "foundation_layer/math/math.hpp"
#include "renderer/command_buffer.hpp"
#include "text/font.hpp"

#include <string>
#include <unordered_map>
#include <vector>

namespace Genesis
{
    class Engine;
    namespace Platform { class InputSystem; }
    namespace Render { class RenderSystem; }

    namespace Game
    {
        struct UiWidgetInfo
        {
            std::string id;
            std::string kind;
            std::string label;
            float x = 0.0f;
            float y = 0.0f;
            float w = 0.0f;
            float h = 0.0f;
            bool hovered = false;
            bool clicked = false;
            bool sheet_fallback = false;
            bool contrast_fallback = false;
            // Index into this frame's command stream; only images use it.
            size_t image_command = 0;
            bool held = false;
        };

        class GameUI
        {
        public:
            GameUI() = default;

            void bind(Render::RenderSystem *render, Platform::InputSystem *input, Engine *engine);
            void clear();
            void detach();
            // Optional per-frame viewport-local mouse override (used by Editor Game Preview).
            void setViewportInputOverride(bool hovered, const Math::Vec2 &mouse_pos, bool mouse_down, bool mouse_pressed,
                                          float wheel_delta = 0.0f);
            void clearViewportInputOverride();
            bool viewportInputOverride(bool &hovered, Math::Vec2 &mouse_pos, bool &mouse_down, bool &mouse_pressed,
                                       float &wheel_delta) const;

            void begin();
            void panel(float x, float y, float w, float h,
                       const Math::Color &bg = Math::Color(0.08f, 0.10f, 0.15f, 0.85f),
                       const Math::Color &border = Math::Color(0.30f, 0.45f, 0.72f, 0.90f),
                       float border_px = 2.0f);
            void label(const std::string &text, float x, float y, float size = 22.0f,
                       const Math::Color &color = Math::Color::white(),
                       Text::TextAlign align = Text::TextAlign::Left, float outline = 0.12f);
            // First contact starting inside the pad owns it until release.
            Math::Vec2 joystick(const std::string &id, float x, float y, float radius, float dead_zone = 0.12f);
            bool button(const std::string &id, const std::string &text, float x, float y, float w, float h,
                        const Math::Color &bg = Math::Color(0.16f, 0.24f, 0.38f, 0.94f),
                        const Math::Color &hover_bg = Math::Color(0.24f, 0.38f, 0.58f, 0.98f),
                        const Math::Color &text_color = Math::Color::white(),
                        float font_size = 20.0f, bool auto_contrast = false);
            // Only the no-UV overload may repair a legacy, squeezed sprite strip.
            void image(const std::string &asset_path, float x, float y, float w, float h,
                       const Math::Color &tint = Math::Color::white());
            void image(const std::string &asset_path, float x, float y, float w, float h,
                       const Math::Vec2 &uv0,
                       const Math::Vec2 &uv1 = Math::Vec2(1.0f, 1.0f),
                       const Math::Color &tint = Math::Color::white());
            // One zero-based cell of a horizontal strip. Invalid input records nothing.
            bool spriteFrame(const std::string &asset_path, float x, float y, float w, float h,
                             int frames, int frame, const Math::Color &tint = Math::Color::white());
            void progressBar(float x, float y, float w, float h, float ratio,
                             const Math::Color &fill = Math::Color(0.22f, 0.82f, 0.45f, 1.0f),
                             const Math::Color &bg = Math::Color(0.12f, 0.14f, 0.18f, 0.90f),
                             const Math::Color &border = Math::Color(0.35f, 0.40f, 0.50f, 0.95f));

            bool hoveredAny() const { return hovered_any_; }
            // Query after drawing the button in this UI frame, independent of other fingers.
            bool buttonDown(const std::string &id) const;
            const std::string &clickedId() const { return clicked_id_; }
            size_t widgetCount() const { return widgets_.size(); }
            const std::vector<UiWidgetInfo> &widgets() const { return widgets_; }
            std::string widgetsJson() const;

        private:
            void ensureAttached();
            std::string resolveTexturePath(const std::string &path) const;
            void recordImage(const std::string &asset_path, float x, float y, float w, float h,
                             const Math::Vec2 &uv0, Math::Vec2 uv1, const Math::Color &tint, bool implicit_uv);
            bool pointInRect(float px, float py, float x, float y, float w, float h) const;

            Render::RenderSystem *render_ = nullptr;
            Platform::InputSystem *input_ = nullptr;
            Engine *engine_ = nullptr;
            Render::CommandBufferPtr cb_;

            Math::Vec2 mouse_pos_ = Math::Vec2(-1.0f, -1.0f);
            std::string mouse_stick_;
            bool mouse_down_ = false;
            bool mouse_pressed_ = false;
            bool viewport_override_enabled_ = false;
            bool viewport_override_hovered_ = false;
            Math::Vec2 viewport_override_pos_ = Math::Vec2(-1.0f, -1.0f);
            bool viewport_override_down_ = false;
            bool viewport_override_pressed_ = false;
            float viewport_override_wheel_ = 0.0f;
            bool hovered_any_ = false;
            std::string clicked_id_;
            std::vector<UiWidgetInfo> widgets_;
            // Includes negative results; survives begin(), reset on scene/UI clear.
            std::unordered_map<std::string, int> sheet_frames_;
        };
    } // namespace Game
} // namespace Genesis

#endif /* __GENESIS_GAME_UI_HPP__ */
