/*
 * Genesis Render - platform layer: input
 *
 * Thin state machine on top of SDL2 events.  The UI layer sets
 * `ui_wants_mouse` / `ui_wants_keyboard` every frame (from ImGui's io flags)
 * so gameplay can avoid acting on clicks that the UI already consumed - the
 * same pattern Piccolo uses with its EditorInputManager.
 */
#ifndef __GENESIS_INPUT_SYSTEM_HPP__
#define __GENESIS_INPUT_SYSTEM_HPP__

#include "foundation_layer/math/math.hpp"

#include <SDL2/SDL.h>

#include <string>
#include <vector>

namespace Genesis
{
    namespace Platform
    {
        struct TouchPoint
        {
            SDL_TouchID touch_id;
            SDL_FingerID finger_id;
            Math::Vec2 start, position, delta;
            bool down = true, pressed = true, moved = false, released = false, cancelled = false;
        };

        class InputSystem
        {
        public:
            static constexpr int kMaxMouseButtons = 5;

            InputSystem();

            // Frame lifecycle ------------------------------------------------
            void beginFrame();                 // clears per-frame edge states
            void processEvent(const SDL_Event &event);

            // Keyboard -------------------------------------------------------
            bool keyDown(SDL_Scancode code) const { return current_.keys[code]; }
            bool keyPressed(SDL_Scancode code) const { return current_.keys[code] && !previous_.keys[code]; }
            bool keyReleased(SDL_Scancode code) const { return !current_.keys[code] && previous_.keys[code]; }
            bool anyKeyPressed() const { return any_key_pressed_; }

            // Convenience aliases used by the demo and by Lua
            bool wDown() const { return keyDown(SDL_SCANCODE_W); }
            bool aDown() const { return keyDown(SDL_SCANCODE_A); }
            bool sDown() const { return keyDown(SDL_SCANCODE_S); }
            bool dDown() const { return keyDown(SDL_SCANCODE_D); }
            bool shiftDown() const { return keyDown(SDL_SCANCODE_LSHIFT) || keyDown(SDL_SCANCODE_RSHIFT); }
            bool ctrlDown() const { return keyDown(SDL_SCANCODE_LCTRL) || keyDown(SDL_SCANCODE_RCTRL); }
            bool altDown() const { return keyDown(SDL_SCANCODE_LALT) || keyDown(SDL_SCANCODE_RALT); }
            bool escapePressed() const { return keyPressed(SDL_SCANCODE_ESCAPE); }
            bool spaceDown() const { return keyDown(SDL_SCANCODE_SPACE); }

            // Mouse ----------------------------------------------------------
            bool mouseDown(int button) const;
            bool mousePressed(int button) const;
            bool mouseReleased(int button) const;
            bool leftDown() const { return mouseDown(0); }
            bool rightDown() const { return mouseDown(2); }

            Math::Vec2 mousePosition() const { return mouse_position_; }
            Math::Vec2 mouseDelta() const { return mouse_delta_; }
            float wheelDelta() const { return wheel_delta_; }

            // Opt in with a logical canvas. A contact survives its release frame;
            // a reused finger ID starts a new contact, even within that frame.
            void setTouchViewport(uint32_t width, uint32_t height);
            bool touchEnabled() const { return touch_viewport_.x > 0 && touch_viewport_.y > 0; }
            const std::vector<TouchPoint> &touches() const { return touches_; }

            // Optional embedded viewport mouse remap (used by Editor Game Preview so
            // scripts reading `input.mouse` / `input:mousePressed` receive viewport-local
            // pixel coordinates and ignore clicks outside the hovered Game viewport).
            void setViewportMouseMap(bool active, bool hovered, const Math::Vec2 &origin,
                                     const Math::Vec2 &scale = Math::Vec2(1.0f, 1.0f))
            {
                vp_mouse_active_ = active;
                vp_mouse_hovered_ = hovered;
                vp_mouse_origin_ = origin;
                vp_mouse_scale_ = scale;
            }
            void clearViewportMouseMap()
            {
                vp_mouse_active_ = false;
                vp_mouse_hovered_ = false;
            }
            bool hasViewportMouseMap() const { return vp_mouse_active_; }
            bool viewportMouseHovered() const { return !vp_mouse_active_ || vp_mouse_hovered_; }
            Math::Vec2 gameplayMousePosition() const
            {
                if (!vp_mouse_active_) return mouse_position_;
                return Math::Vec2((mouse_position_.x - vp_mouse_origin_.x) * vp_mouse_scale_.x,
                                  (mouse_position_.y - vp_mouse_origin_.y) * vp_mouse_scale_.y);
            }
            bool gameplayMouseDown(int button) const { return (!vp_mouse_active_ || vp_mouse_hovered_) && mouseDown(button); }
            bool gameplayMousePressed(int button) const { return (!vp_mouse_active_ || vp_mouse_hovered_) && mousePressed(button); }
            bool gameplayMouseReleased(int button) const { return (!vp_mouse_active_ || vp_mouse_hovered_) && mouseReleased(button); }

            // Synthetic input injection (headless playtest & automated QA).
            // Queued events are applied identically to SDL2 events on the next
            // flushSyntheticEvents() call (invoked by Engine::tick() right
            // after window_.pollEvents), adding zero overhead when unused.
            void injectKey(SDL_Scancode code, bool down);
            void injectMouseMove(float x, float y);
            void injectMouseMove(float x, float y, float dx, float dy);
            void injectMouseButton(int button, bool down, float x = -1.0f, float y = -1.0f);
            void injectWheel(float delta);
            void injectText(const std::string &utf8);
            void clearSyntheticInputs();
            void flushSyntheticEvents();

            // UI consumption flags (written by the UI system each frame)
            bool ui_wants_mouse = false;
            bool ui_wants_keyboard = false;
            // When true the UI consumed the current mouse event; gameplay should
            // ignore it (e.g. do not start an orbit drag).
            bool ui_captured_mouse_this_frame = false;

            // Text input (forwarded to ImGui / editor fields)
            const std::string &textInput() const { return text_input_; }
            const std::vector<std::string> &droppedFiles() const { return dropped_files_; }

        private:
            struct SyntheticEvent
            {
                enum class Kind : uint8_t
                {
                    Key,
                    MouseMove,
                    MouseButton,
                    Wheel,
                    Text
                };
                Kind kind = Kind::Key;
                SDL_Scancode scancode = SDL_SCANCODE_UNKNOWN;
                int button = 0;
                bool down = false;
                bool explicit_delta = false;
                bool has_position = false;
                float x = 0.0f, y = 0.0f, dx = 0.0f, dy = 0.0f;
                std::string text;
            };

            struct KeyState
            {
                bool keys[SDL_NUM_SCANCODES] = {false};
            };
            KeyState current_;   // state at the end of the current frame
            KeyState previous_;  // state at the beginning of the current frame

            bool mouse_current_[kMaxMouseButtons] = {false};
            // Preserve both edges when a complete click lands between two frames.
            bool mouse_pressed_[kMaxMouseButtons] = {false};
            bool mouse_released_[kMaxMouseButtons] = {false};
            void updateMouseButton(int button, bool down);
            void processTouch(const SDL_TouchFingerEvent &event);
            void releaseInputs();
            Math::Vec2 touch_viewport_;
            std::vector<TouchPoint> touches_;

            Math::Vec2 mouse_position_ = Math::Vec2(0.0f);
            Math::Vec2 mouse_delta_ = Math::Vec2(0.0f);
            float wheel_delta_ = 0.0f;
            bool vp_mouse_active_ = false;
            bool vp_mouse_hovered_ = false;
            Math::Vec2 vp_mouse_origin_ = Math::Vec2(0.0f);
            Math::Vec2 vp_mouse_scale_ = Math::Vec2(1.0f, 1.0f);
            bool any_key_pressed_ = false;
            std::string text_input_;
            std::vector<std::string> dropped_files_;
            std::vector<SyntheticEvent> synthetic_queue_;
        };

    } // namespace Platform
} // namespace Genesis

#endif /* __GENESIS_INPUT_SYSTEM_HPP__ */
