/*
 * Genesis Render - lightweight immediate-mode in-game 2D UI implementation
 */
#include "game/game_ui.hpp"
#include "engine/engine.hpp"
#include "platform_layer/input_system.hpp"
#include "renderer/render_system.hpp"
#include "resource/resource_types.hpp"

#include "external/json.hpp"

#include <algorithm>

namespace Genesis
{
    namespace Game
    {
        using Json = nlohmann::json;

        void GameUI::bind(Render::RenderSystem *render, Platform::InputSystem *input, Engine *engine)
        {
            render_ = render;
            input_ = input;
            engine_ = engine;
        }

        void GameUI::clear()
        {
            if (cb_) cb_->clear();
            widgets_.clear();
            hovered_any_ = false;
            clicked_id_.clear();
        }

        void GameUI::setViewportInputOverride(bool hovered, const Math::Vec2 &mouse_pos, bool mouse_down, bool mouse_pressed)
        {
            viewport_override_enabled_ = true;
            viewport_override_hovered_ = hovered;
            viewport_override_pos_ = mouse_pos;
            viewport_override_down_ = hovered && mouse_down;
            viewport_override_pressed_ = hovered && mouse_pressed;
        }

        void GameUI::clearViewportInputOverride()
        {
            viewport_override_enabled_ = false;
            viewport_override_hovered_ = false;
            viewport_override_pos_ = Math::Vec2(-1.0f, -1.0f);
            viewport_override_down_ = false;
            viewport_override_pressed_ = false;
        }

        void GameUI::detach()
        {
            if (render_ && cb_)
                render_->removeCommandBuffer(Render::CameraEvent::Overlay, cb_);
            cb_.reset();
            widgets_.clear();
            hovered_any_ = false;
            clicked_id_.clear();
        }

        void GameUI::ensureAttached()
        {
            if (!render_) return;
            if (!cb_) cb_ = std::make_shared<Render::CommandBuffer>("genesis.game_ui");
            const auto &list = render_->commandBuffers(Render::CameraEvent::Overlay);
            if (std::find(list.begin(), list.end(), cb_) == list.end())
                render_->addCommandBuffer(Render::CameraEvent::Overlay, cb_);
        }

        std::string GameUI::resolveTexturePath(const std::string &path) const
        {
            if (path.empty()) return {};
            if (ResourceIO::fileExists(path)) return path;
            if (engine_)
            {
                if (!engine_->packageRoot().empty())
                {
                    std::string p = ResourceIO::joinPath(engine_->packageRoot(), path);
                    if (ResourceIO::fileExists(p)) return p;
                }
                if (!engine_->config().asset_dir.empty())
                {
                    std::string p = ResourceIO::joinPath(engine_->config().asset_dir, path);
                    if (ResourceIO::fileExists(p)) return p;
                }
            }
            return path;
        }

        bool GameUI::pointInRect(float px, float py, float x, float y, float w, float h) const
        {
            return px >= x && px <= (x + w) && py >= y && py <= (y + h);
        }

        void GameUI::begin()
        {
            ensureAttached();
            if (cb_) cb_->clear();
            widgets_.clear();
            hovered_any_ = false;
            clicked_id_.clear();
            if (viewport_override_enabled_)
            {
                if (viewport_override_hovered_)
                {
                    mouse_pos_ = viewport_override_pos_;
                    mouse_down_ = viewport_override_down_;
                    mouse_pressed_ = viewport_override_pressed_;
                }
                else
                {
                    mouse_pos_ = Math::Vec2(-1.0f, -1.0f);
                    mouse_down_ = false;
                    mouse_pressed_ = false;
                }
            }
            else if (input_ && !input_->ui_wants_mouse)
            {
                mouse_pos_ = input_->mousePosition();
                mouse_down_ = input_->mouseDown(0);
                mouse_pressed_ = input_->mousePressed(0);
            }
            else
            {
                mouse_pos_ = Math::Vec2(-1.0f, -1.0f);
                mouse_down_ = false;
                mouse_pressed_ = false;
            }
        }

        void GameUI::panel(float x, float y, float w, float h, const Math::Color &bg,
                           const Math::Color &border, float border_px)
        {
            ensureAttached();
            if (!cb_) return;
            cb_->drawRect(x, y, w, h, bg);
            if (border_px > 0.0f && border.a > 0.0f)
                cb_->drawRectOutline(x, y, w, h, border, border_px);
        }

        void GameUI::label(const std::string &text, float x, float y, float size, const Math::Color &color,
                           Text::TextAlign align, float outline)
        {
            ensureAttached();
            if (!cb_) return;
            cb_->drawText(text, x, y, size, color, align, outline, Math::Color(0.0f, 0.0f, 0.0f, 0.85f));
            widgets_.push_back(UiWidgetInfo{"", "label", text, x, y, 0.0f, size, false, false});
        }

        bool GameUI::button(const std::string &id, const std::string &text, float x, float y, float w, float h,
                            const Math::Color &bg, const Math::Color &hover_bg, const Math::Color &text_color,
                            float font_size)
        {
            ensureAttached();
            if (!cb_) return false;

            const bool hovered = pointInRect(mouse_pos_.x, mouse_pos_.y, x, y, w, h);
            const bool pressed = hovered && mouse_down_;
            const bool clicked = hovered && mouse_pressed_;
            if (hovered) hovered_any_ = true;
            if (clicked) clicked_id_ = id;

            Math::Color fill = hovered ? hover_bg : bg;
            if (pressed) fill = Math::Color(fill.r * 0.78f, fill.g * 0.78f, fill.b * 0.78f, fill.a);
            const Math::Color border = hovered
                                           ? Math::Color(0.85f, 0.92f, 1.0f, 0.95f)
                                           : Math::Color(0.45f, 0.56f, 0.76f, 0.85f);

            cb_->drawRect(x, y, w, h, fill);
            cb_->drawRectOutline(x, y, w, h, border, hovered ? 2.5f : 1.5f);
            const float text_y = y + std::max(2.0f, (h - font_size) * 0.5f);
            cb_->drawText(text, x + w * 0.5f, text_y, font_size, text_color,
                          Text::TextAlign::Center, 0.14f, Math::Color(0.0f, 0.0f, 0.0f, 0.85f));

            widgets_.push_back(UiWidgetInfo{id, "button", text, x, y, w, h, hovered, clicked});
            return clicked;
        }

        void GameUI::image(const std::string &asset_path, float x, float y, float w, float h,
                           const Math::Vec2 &uv0, const Math::Vec2 &uv1, const Math::Color &tint)
        {
            ensureAttached();
            if (!cb_) return;
            cb_->drawTexture(resolveTexturePath(asset_path), x, y, w, h, uv0, uv1, tint,
                             Render::Blend2D::Alpha, 0.0f, true);
            widgets_.push_back(UiWidgetInfo{"", "image", asset_path, x, y, w, h, false, false});
        }

        void GameUI::progressBar(float x, float y, float w, float h, float ratio, const Math::Color &fill,
                                 const Math::Color &bg, const Math::Color &border)
        {
            ensureAttached();
            if (!cb_) return;
            const float r = std::clamp(ratio, 0.0f, 1.0f);
            cb_->drawRect(x, y, w, h, bg);
            if (r > 0.0f) cb_->drawRect(x + 2.0f, y + 2.0f, std::max(0.0f, (w - 4.0f) * r), std::max(1.0f, h - 4.0f), fill);
            cb_->drawRectOutline(x, y, w, h, border, 1.5f);
            widgets_.push_back(UiWidgetInfo{"", "progress_bar", "", x, y, w, h, false, false});
        }

        std::string GameUI::widgetsJson() const
        {
            Json arr = Json::array();
            for (const UiWidgetInfo &w : widgets_)
            {
                Json item;
                if (!w.id.empty()) item["id"] = w.id;
                item["kind"] = w.kind;
                if (!w.label.empty()) item["label"] = w.label;
                item["x"] = w.x;
                item["y"] = w.y;
                item["w"] = w.w;
                item["h"] = w.h;
                if (w.kind == "button")
                {
                    item["hovered"] = w.hovered;
                    item["clicked"] = w.clicked;
                }
                arr.push_back(std::move(item));
            }
            return arr.dump();
        }
    } // namespace Game
} // namespace Genesis
