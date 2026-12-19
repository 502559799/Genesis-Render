/*
 * Genesis Render - platform layer implementation (input)
 */
#include "platform_layer/input_system.hpp"
#include "foundation_layer/genesis_log.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Genesis
{
    namespace Platform
    {
        InputSystem::InputSystem()
        {
            std::memset(&current_, 0, sizeof(current_));
            std::memset(&previous_, 0, sizeof(previous_));
        }

        void InputSystem::beginFrame()
        {
            previous_ = current_;
            std::memset(mouse_pressed_, 0, sizeof(mouse_pressed_));
            std::memset(mouse_released_, 0, sizeof(mouse_released_));
            mouse_delta_ = Math::Vec2(0.0f);
            touches_.erase(std::remove_if(touches_.begin(), touches_.end(),
                                          [](const TouchPoint &p) { return !p.down; }), touches_.end());
            for (auto &p : touches_)
            {
                p.pressed = p.moved = false;
                p.delta = {};
            }
            wheel_delta_ = 0.0f;
            any_key_pressed_ = false;
            text_input_.clear();
            dropped_files_.clear();
            ui_captured_mouse_this_frame = false;
        }

        void InputSystem::processEvent(const SDL_Event &event)
        {
            switch (event.type)
            {
            case SDL_DROPFILE:
                if (event.drop.file) dropped_files_.emplace_back(event.drop.file);
                break;
            case SDL_KEYDOWN:
            {
                SDL_Scancode code = event.key.keysym.scancode;
                if (code >= 0 && code < SDL_NUM_SCANCODES)
                {
                    if (!current_.keys[code]) any_key_pressed_ = true;
                    current_.keys[code] = true;
                }
                if (!event.key.repeat)
                {
                    // Reserved for future action mapping (jump/fire/...)
                }
                break;
            }
            case SDL_KEYUP:
            {
                SDL_Scancode code = event.key.keysym.scancode;
                if (code >= 0 && code < SDL_NUM_SCANCODES) current_.keys[code] = false;
                break;
            }
            case SDL_FINGERDOWN:
            case SDL_FINGERMOTION:
            case SDL_FINGERUP:
                // SDL already sends the primary contact as mouse events.
                processTouch(event.tfinger);
                break;
            case SDL_MOUSEMOTION:
                mouse_position_ = Math::Vec2((float)event.motion.x, (float)event.motion.y);
                mouse_delta_.x += (float)event.motion.xrel;
                mouse_delta_.y += (float)event.motion.yrel;
                break;
            case SDL_MOUSEBUTTONDOWN:
            case SDL_MOUSEBUTTONUP:
            {
                int index = -1;
                switch (event.button.button)
                {
                case SDL_BUTTON_LEFT: index = 0; break;
                case SDL_BUTTON_MIDDLE: index = 1; break;
                case SDL_BUTTON_RIGHT: index = 2; break;
                case SDL_BUTTON_X1: index = 3; break;
                case SDL_BUTTON_X2: index = 4; break;
                default: break;
                }
                if (index >= 0 && index < kMaxMouseButtons)
                {
                    updateMouseButton(index, event.type == SDL_MOUSEBUTTONDOWN);
                }
                mouse_position_ = Math::Vec2((float)event.button.x, (float)event.button.y);
                break;
            }
            case SDL_MOUSEWHEEL:
                wheel_delta_ += (float)event.wheel.y;
                break;
            case SDL_TEXTINPUT:
                text_input_ += event.text.text;
                break;
            case SDL_WINDOWEVENT:
                if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) releaseInputs();
                break;
            case SDL_APP_WILLENTERBACKGROUND:
            case SDL_APP_DIDENTERBACKGROUND:
                if (touch_viewport_.x > 0) releaseInputs();
                break;
            default:
                break;
            }
        }

        void InputSystem::setTouchViewport(uint32_t width, uint32_t height)
        {
            if (!width || !height)
            {
                touches_.clear();
                touch_viewport_ = {};
                return;
            }
            const Math::Vec2 size{float(width), float(height)};
            if (size == touch_viewport_) return;
            // A resize can land after event polling but before scripts run.
            for (auto &p : touches_)
                for (auto *v : {&p.start, &p.position, &p.delta})
                {
                    v->x *= size.x / touch_viewport_.x;
                    v->y *= size.y / touch_viewport_.y;
                }
            touch_viewport_ = size;
        }

        void InputSystem::processTouch(const SDL_TouchFingerEvent &event)
        {
            if (!touch_viewport_.x || event.touchId == SDL_MOUSE_TOUCHID) return;
            auto it = std::find_if(touches_.begin(), touches_.end(), [&](const TouchPoint &p) {
                return p.down && p.finger_id == event.fingerId && p.touch_id == event.touchId;
            });
            const Math::Vec2 pos(event.x * touch_viewport_.x, event.y * touch_viewport_.y);
            const bool valid = std::isfinite(pos.x) && std::isfinite(pos.y);
            if (event.type == SDL_FINGERDOWN)
            {
                if (it == touches_.end() && valid)
                    touches_.push_back({event.touchId, event.fingerId, pos, pos, {}});
                return;
            }
            if (it == touches_.end()) return; // late motion/up after focus loss
            if (valid && !(pos == it->position))
            {
                it->delta += pos - it->position;
                it->position = pos;
                it->moved = true;
            }
            if (event.type == SDL_FINGERUP)
            {
                it->down = false;
                it->released = true;
            }
        }

        void InputSystem::releaseInputs()
        {
            std::memset(&current_, 0, sizeof(current_));
            std::memset(mouse_pressed_, 0, sizeof(mouse_pressed_));
            for (int index = 0; index < kMaxMouseButtons; ++index)
                updateMouseButton(index, false);
            for (auto &p : touches_)
            {
                if (!p.down) continue;
                p.down = p.pressed = false;
                p.released = p.cancelled = true;
            }
        }

        void InputSystem::updateMouseButton(int button, bool down)
        {
            if (down && ui_wants_mouse) ui_captured_mouse_this_frame = true;
            if (mouse_current_[button] == down) return;
            mouse_current_[button] = down;
            if (down) mouse_pressed_[button] = true;
            else mouse_released_[button] = true;
        }

        bool InputSystem::mouseDown(int button) const
        {
            return (button >= 0 && button < kMaxMouseButtons) ? mouse_current_[button] : false;
        }

        bool InputSystem::mousePressed(int button) const
        {
            if (button < 0 || button >= kMaxMouseButtons) return false;
            return mouse_pressed_[button];
        }

        bool InputSystem::mouseReleased(int button) const
        {
            if (button < 0 || button >= kMaxMouseButtons) return false;
            return mouse_released_[button];
        }

        void InputSystem::injectKey(SDL_Scancode code, bool down)
        {
            if (code < 0 || code >= SDL_NUM_SCANCODES) return;
            SyntheticEvent ev;
            ev.kind = SyntheticEvent::Kind::Key;
            ev.scancode = code;
            ev.down = down;
            synthetic_queue_.push_back(std::move(ev));
        }

        void InputSystem::injectMouseMove(float x, float y)
        {
            SyntheticEvent ev;
            ev.kind = SyntheticEvent::Kind::MouseMove;
            ev.x = x;
            ev.y = y;
            ev.explicit_delta = false;
            synthetic_queue_.push_back(std::move(ev));
        }

        void InputSystem::injectMouseMove(float x, float y, float dx, float dy)
        {
            SyntheticEvent ev;
            ev.kind = SyntheticEvent::Kind::MouseMove;
            ev.x = x;
            ev.y = y;
            ev.dx = dx;
            ev.dy = dy;
            ev.explicit_delta = true;
            synthetic_queue_.push_back(std::move(ev));
        }

        void InputSystem::injectMouseButton(int button, bool down, float x, float y)
        {
            if (button < 0 || button >= kMaxMouseButtons) return;
            SyntheticEvent ev;
            ev.kind = SyntheticEvent::Kind::MouseButton;
            ev.button = button;
            ev.down = down;
            if (x >= 0.0f && y >= 0.0f)
            {
                ev.has_position = true;
                ev.x = x;
                ev.y = y;
            }
            synthetic_queue_.push_back(std::move(ev));
        }

        void InputSystem::injectWheel(float delta)
        {
            SyntheticEvent ev;
            ev.kind = SyntheticEvent::Kind::Wheel;
            ev.dy = delta;
            synthetic_queue_.push_back(std::move(ev));
        }

        void InputSystem::injectText(const std::string &utf8)
        {
            if (utf8.empty()) return;
            SyntheticEvent ev;
            ev.kind = SyntheticEvent::Kind::Text;
            ev.text = utf8;
            synthetic_queue_.push_back(std::move(ev));
        }

        void InputSystem::clearSyntheticInputs()
        {
            synthetic_queue_.clear();
        }

        void InputSystem::flushSyntheticEvents()
        {
            if (synthetic_queue_.empty()) return;
            for (const SyntheticEvent &ev : synthetic_queue_)
            {
                switch (ev.kind)
                {
                case SyntheticEvent::Kind::Key:
                    if (ev.down && !current_.keys[ev.scancode]) any_key_pressed_ = true;
                    current_.keys[ev.scancode] = ev.down;
                    break;
                case SyntheticEvent::Kind::MouseMove:
                    if (ev.explicit_delta)
                        mouse_delta_ += Math::Vec2(ev.dx, ev.dy);
                    else
                        mouse_delta_ += Math::Vec2(ev.x - mouse_position_.x, ev.y - mouse_position_.y);
                    mouse_position_ = Math::Vec2(ev.x, ev.y);
                    break;
                case SyntheticEvent::Kind::MouseButton:
                    updateMouseButton(ev.button, ev.down);
                    if (ev.has_position) mouse_position_ = Math::Vec2(ev.x, ev.y);
                    break;
                case SyntheticEvent::Kind::Wheel:
                    wheel_delta_ += ev.dy;
                    break;
                case SyntheticEvent::Kind::Text:
                    text_input_ += ev.text;
                    break;
                }
            }
            synthetic_queue_.clear();
        }

    } // namespace Platform
} // namespace Genesis
