/*
 * Genesis Render - lightweight immediate-mode in-game 2D UI implementation
 */
#include "game/game_ui.hpp"
#include "engine/engine.hpp"
#include "platform_layer/input_system.hpp"
#include "renderer/render_system.hpp"
#include "resource/resource_types.hpp"

#include "external/json.hpp"
#include "external/stb_image.h"

#include <algorithm>
#include <cmath>

namespace Genesis
{
    namespace Game
    {
        using Json = nlohmann::json;

        namespace
        {
            float uiLuminance(const Math::Color &color)
            {
                const Math::Color c = color.toLinear();
                return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b;
            }

            int detectSpriteStrip(const std::string &path, Render::RenderSystem &render)
            {
                // tools/studio_checks.py requests 64px square cells, up to 8.
                // Skip short strips (ambiguous with ordinary wide images) and
                // require a visible subject, clear gutters and distinct frames.
                constexpr int cell_size = 64;
                int width = 0, height = 0, channels = 0;
                if (ResourceIO::pathExtension(path) != "png" ||
                    !stbi_info(path.c_str(), &width, &height, &channels) || channels != 4 ||
                    height != cell_size || width % cell_size != 0)
                    return 0;
                const int frames = width / cell_size;
                if (frames < 4 || frames > 8) return 0;

                const auto image = ResourceIO::loadImage(path);
                if (!image || image->width != (uint32_t)width || image->height != (uint32_t)height ||
                    image->channels != 4 || image->pixels.size() != image->ldrSizeBytes())
                    return 0;

                // Share this decode with DrawTexture's normal path cache. Recording
                // command buffers without a GPU (e.g. playtest inspection) also works.
                if (render.hdrTarget())
                    render.scene().textures().acquire(TextureRef{path, image, false, true}, false);

                bool varied = false;
                for (int cell = 0; cell < frames; ++cell)
                {
                    int visible = 0;
                    for (int y = 0; y < height; ++y)
                    {
                        const auto *first = image->pixels.data() + y * width * 4;
                        const auto *row = first + cell * cell_size * 4;
                        if (row[3] || row[cell_size * 4 - 1]) return 0;
                        if (row[(cell_size / 2) * 4 + 3] >= 128) ++visible;
                        if (cell && !varied) varied = !std::equal(first, first + cell_size * 4, row);
                    }
                    if (visible < height / 4) return 0;
                }
                return varied ? frames : 0;
            }
        } // namespace

        void GameUI::bind(Render::RenderSystem *render, Platform::InputSystem *input, Engine *engine)
        {
            sheet_frames_.clear();
            render_ = render;
            input_ = input;
            engine_ = engine;
        }

        void GameUI::clear()
        {
            if (cb_) cb_->clear();
            sheet_frames_.clear();
            widgets_.clear();
            mouse_stick_.clear();
            hovered_any_ = false;
            clicked_id_.clear();
        }

        void GameUI::setViewportInputOverride(bool hovered, const Math::Vec2 &mouse_pos, bool mouse_down, bool mouse_pressed,
                                              float wheel_delta)
        {
            viewport_override_enabled_ = true;
            viewport_override_hovered_ = hovered;
            viewport_override_pos_ = mouse_pos;
            viewport_override_down_ = hovered && mouse_down;
            viewport_override_pressed_ = hovered && mouse_pressed;
            viewport_override_wheel_ = hovered ? wheel_delta : 0.0f;
        }

        void GameUI::clearViewportInputOverride()
        {
            viewport_override_enabled_ = false;
            viewport_override_hovered_ = false;
            viewport_override_pos_ = Math::Vec2(-1.0f, -1.0f);
            viewport_override_down_ = false;
            viewport_override_pressed_ = false;
            viewport_override_wheel_ = 0.0f;
        }

        bool GameUI::viewportInputOverride(bool &hovered, Math::Vec2 &mouse_pos, bool &mouse_down,
                                           bool &mouse_pressed, float &wheel_delta) const
        {
            if (!viewport_override_enabled_) return false;
            hovered = viewport_override_hovered_;
            mouse_pos = viewport_override_pos_;
            mouse_down = viewport_override_down_;
            mouse_pressed = viewport_override_pressed_;
            wheel_delta = viewport_override_wheel_;
            return true;
        }

        void GameUI::detach()
        {
            if (render_ && cb_)
                render_->removeCommandBuffer(Render::CameraEvent::Overlay, cb_);
            cb_.reset();
            clear();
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
            if (!mouse_down_ || mouse_pressed_) mouse_stick_.clear();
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

        Math::Vec2 GameUI::joystick(const std::string &id, float x, float y, float radius, float dead_zone)
        {
            if (id.empty() || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(radius) ||
                radius <= 0 || !std::isfinite(dead_zone) || dead_zone < 0 || dead_zone >= 1) return {};
            auto inside = [&](Math::Vec2 p) { return std::hypot(p.x - x, p.y - y) <= radius; };
            const Math::Vec2 center(x, y);
            auto pos = center;
            bool active = false;
            if (!viewport_override_enabled_ && input_ && !input_->touches().empty())
            {
                // Do not count SDL's synthetic primary mouse a second time.
                for (const auto &point : input_->touches())
                {
                    if (!point.down || !inside(point.start)) continue;
                    pos = point.position;
                    active = true;
                    break;
                }
            }
            else if (mouse_down_)
            {
                if (mouse_pressed_ && mouse_stick_.empty() && inside(mouse_pos_)) mouse_stick_ = id;
                if (mouse_stick_ == id) { pos = mouse_pos_; active = true; }
            }
            const auto axis = (pos - center) / radius;
            const float length = std::hypot(axis.x, axis.y);
            const float travel = std::min(length, 1.f);
            const auto direction = length > 0 ? axis / length : Math::Vec2(0.f);
            const auto thumb = center + direction * (travel * radius * .74f);
            const float half = radius * .24f;
            panel(x - radius, y - radius, radius * 2, radius * 2, Math::Color(.08f, .12f, .22f, .54f));
            panel(thumb.x - half, thumb.y - half, half * 2, half * 2,
                  active ? Math::Color(.15f, .8f, 1.f, .9f) : Math::Color(.6f, .7f, .85f, .75f));
            widgets_.push_back({id, "joystick", "", x - radius, y - radius, 2 * radius, 2 * radius, active, false});
            hovered_any_ |= active;
            return direction * (std::max(0.f, travel - dead_zone) / (1.f - dead_zone));
        }

        bool GameUI::button(const std::string &id, const std::string &text, float x, float y, float w, float h,
                            const Math::Color &bg, const Math::Color &hover_bg, const Math::Color &text_color,
                            float font_size, bool auto_contrast)
        {
            ensureAttached();
            if (!cb_) return false;

            bool hovered = mouse_stick_.empty() && pointInRect(mouse_pos_.x, mouse_pos_.y, x, y, w, h);
            bool pressed = hovered && mouse_down_;
            bool clicked = hovered && mouse_pressed_;
            // A second finger can tap a button while the first steers.
            if (!viewport_override_enabled_ && input_ && !input_->ui_wants_mouse && !input_->touches().empty())
            {
                hovered = pressed = clicked = false;
                for (const auto &p : input_->touches())
                {
                    if (p.cancelled || !pointInRect(p.start.x, p.start.y, x, y, w, h)) continue;
                    clicked |= p.pressed;
                    pressed |= p.down && pointInRect(p.position.x, p.position.y, x, y, w, h);
                }
                hovered = pressed || clicked;
            }
            if (hovered) hovered_any_ = true;
            if (clicked) clicked_id_ = id;

            Math::Color fill = hovered ? hover_bg : bg;
            if (pressed) fill = Math::Color(fill.r * 0.78f, fill.g * 0.78f, fill.b * 0.78f, fill.a);
            const Math::Color border = hovered
                                           ? Math::Color(0.85f, 0.92f, 1.0f, 0.95f)
                                           : Math::Color(0.45f, 0.56f, 0.76f, 0.85f);

            cb_->drawRect(x, y, w, h, fill);
            cb_->drawRectOutline(x, y, w, h, border, hovered ? 2.5f : 1.5f);
            Math::Color ink = text_color;
            bool corrected = false;
            if (auto_contrast && fill.a >= 0.5f)
            {
                const float bg_lum = uiLuminance(fill), fg_lum = uiLuminance(ink);
                if (std::max(bg_lum, fg_lum) + 0.05f < 4.5f * (std::min(bg_lum, fg_lum) + 0.05f))
                {
                    ink = bg_lum < 0.18f ? Math::Color::white() : Math::Color::black();
                    corrected = true;
                }
            }

            // Measure in ems so an oversized request never has to be laid out at
            // that size. Keep the hit rectangle and the requested size when it fits.
            const Text::Font *font = render_->font();
            const Math::Vec2 em = font ? font->measure(text, 1.0f) : Math::Vec2(0.0f, 1.0f);
            if (!std::isfinite(font_size) || font_size <= 0.0f) font_size = 20.0f;
            if (em.x > 0.0f) font_size = std::min(font_size, std::max(0.0f, w - 8.0f) / em.x);
            if (em.y > 0.0f) font_size = std::min(font_size, std::max(0.0f, h - 4.0f) / em.y);
            const float text_y = y + (h - em.y * font_size) * 0.5f;
            cb_->drawText(text, x + w * 0.5f, text_y, font_size, ink,
                          Text::TextAlign::Center, 0.14f, Math::Color(0.0f, 0.0f, 0.0f, 0.85f));

            widgets_.push_back(UiWidgetInfo{id, "button", text, x, y, w, h, hovered, clicked, false, corrected});
            widgets_.back().held = pressed;
            return clicked;
        }

        bool GameUI::buttonDown(const std::string &id) const
        {
            if (id.empty()) return false;
            for (auto it = widgets_.rbegin(); it != widgets_.rend(); ++it)
                if (it->kind == "button" && it->id == id) return it->held;
            return false;
        }

        void GameUI::image(const std::string &asset_path, float x, float y, float w, float h, const Math::Color &tint)
        {
            recordImage(asset_path, x, y, w, h, Math::Vec2(0.0f), Math::Vec2(1.0f), tint, true);
        }

        void GameUI::image(const std::string &asset_path, float x, float y, float w, float h,
                           const Math::Vec2 &uv0, const Math::Vec2 &uv1, const Math::Color &tint)
        {
            recordImage(asset_path, x, y, w, h, uv0, uv1, tint, false);
        }

        bool GameUI::spriteFrame(const std::string &asset_path, float x, float y, float w, float h,
                                 int frames, int frame, const Math::Color &tint)
        {
            if (!render_ || asset_path.empty() || frames < 1 || frames > 4096 || frame < 0 || frame >= frames ||
                !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(w) || !std::isfinite(h) || w <= 0 || h <= 0 ||
                !std::isfinite(tint.r) || !std::isfinite(tint.g) || !std::isfinite(tint.b) || !std::isfinite(tint.a))
                return false;
            image(asset_path, x, y, w, h, Math::Vec2(float(frame) / frames, 0.0f),
                  Math::Vec2(float(frame + 1) / frames, 1.0f), tint);
            return true;
        }

        void GameUI::recordImage(const std::string &asset_path, float x, float y, float w, float h,
                                 const Math::Vec2 &uv0, Math::Vec2 uv1, const Math::Color &tint, bool implicit_uv)
        {
            ensureAttached();
            if (!cb_) return;
            const std::string path = resolveTexturePath(asset_path);
            bool fallback = false;
            if (implicit_uv && h > 0.0f && w >= h * 0.8f && w <= h * 1.25f)
            {
                auto [it, inserted] = sheet_frames_.try_emplace(path, 0);
                if (inserted) it->second = detectSpriteStrip(path, *render_);
                if (it->second > 0)
                {
                    // No reliable animation clock or pause state is supplied by image().
                    // Keep legacy menus deterministic; explicit spriteFrame owns playback.
                    uv1.x = 1.0f / it->second;
                    fallback = true;
                }
            }
            // The HUD, like screen-space sprites, is drawn after the linear-to-display conversion.
            cb_->drawTexture(path, x, y, w, h, uv0, uv1, tint, Render::Blend2D::Alpha, 0.0f, false);
            widgets_.push_back(UiWidgetInfo{"", "image", asset_path, x, y, w, h, false, false, fallback});
            widgets_.back().image_command = cb_->size() - 1;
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
                if (w.sheet_fallback) item["sheet_fallback"] = true;
                if (w.contrast_fallback) item["contrast_fallback"] = true;
                if (w.kind == "image" && cb_ && w.image_command < cb_->size())
                {
                    // Inspect the selected cell, including legacy UV correction.
                    // Don't expose the resolved filesystem path from the command.
                    const auto &cmd = cb_->commands()[w.image_command];
                    item["uv"] = {cmd.v1.x, cmd.v1.y, cmd.v1.z, cmd.v1.w};
                    item["tint"] = {cmd.c0.r, cmd.c0.g, cmd.c0.b, cmd.c0.a};
                }
                if (w.kind == "button")
                {
                    item["hovered"] = w.hovered;
                    item["clicked"] = w.clicked;
                    item["held"] = w.held;
                }
                arr.push_back(std::move(item));
            }
            return arr.dump();
        }
    } // namespace Game
} // namespace Genesis
