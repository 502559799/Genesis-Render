/*
 * Genesis Render - platform layer implementation (window)
 */
#include "platform_layer/window_system.hpp"
#include "foundation_layer/genesis_log.hpp"

#if !defined(__EMSCRIPTEN__)
#include <SDL2/SDL_vulkan.h>
#include <SDL2/SDL_metal.h>
#else
#include <emscripten/emscripten.h>
#include <emscripten/html5.h>
#endif

namespace Genesis
{
    namespace Platform
    {
        static bool s_sdl_initialized = false;
        static int s_sdl_refcount = 0;
#if defined(GENESIS_MOBILE) && defined(__APPLE__)
        bool attachPlayerWindow(SDL_Window *window);
#endif

        bool WindowSystem::sdlInitialized() { return s_sdl_initialized; }

        WindowSystem::~WindowSystem()
        {
            shutdown();
        }

        bool WindowSystem::initialize(const WindowDesc &desc)
        {
            if (!s_sdl_initialized)
            {
                if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_TIMER | SDL_INIT_GAMECONTROLLER) != 0)
                {
                    GEN_LOG_ERROR("[Window] SDL_Init failed: %s", SDL_GetError());
                    return false;
                }
                s_sdl_initialized = true;
            }
            ++s_sdl_refcount;

            backend_ = desc.backend;
            minimized_ = false;

            Uint32 flags = 0;
#if defined(__EMSCRIPTEN__)
            // The emdawnwebgpu port owns the <canvas> device/surface; asking SDL
            // for an OpenGL/Vulkan context would make it create a WebGL context
            // we never use.  Only the WebGPU backend is shipped for the web.
            if (desc.backend != RHI::BackendType::WebGPU)
                flags |= SDL_WINDOW_OPENGL;
#else
            if (desc.backend == RHI::BackendType::Vulkan)
            {
                flags |= SDL_WINDOW_VULKAN;
            }
            else if (desc.backend == RHI::BackendType::Metal
#if defined(__APPLE__)
                     || desc.backend == RHI::BackendType::WebGPU
#endif
                    )
            {
                flags |= SDL_WINDOW_METAL; // macOS: CAMetalLayer hosting
            }
            else if (desc.backend == RHI::BackendType::OpenGL)
            {
                flags |= SDL_WINDOW_OPENGL;
            }
#endif
            if (desc.resizable) flags |= SDL_WINDOW_RESIZABLE;
#if defined(GENESIS_MOBILE) && defined(__APPLE__)
            // SDL replaces the temporary UIKit view with the Metal view while
            // creating the device. Keep the controller off screen until then.
            flags |= SDL_WINDOW_HIDDEN;
#else
            if (desc.hidden) flags |= SDL_WINDOW_HIDDEN;
#endif
#if defined(__EMSCRIPTEN__)
            // On web the RHI fixes the canvas drawing-buffer size; SDL high-DPI
            // handling would otherwise multiply it by devicePixelRatio.
            (void)desc.high_dpi;
#else
            if (desc.high_dpi) flags |= SDL_WINDOW_ALLOW_HIGHDPI;
#endif
            if (desc.fullscreen) flags |= SDL_WINDOW_FULLSCREEN_DESKTOP;

            window_ = SDL_CreateWindow(desc.title.c_str(), desc.x, desc.y, (int)desc.width, (int)desc.height, flags);
            if (!window_)
            {
                GEN_LOG_ERROR("[Window] SDL_CreateWindow failed: %s", SDL_GetError());
                return false;
            }
#if defined(GENESIS_MOBILE) && defined(__APPLE__)
            if (!attachPlayerWindow(window_))
            {
                GEN_LOG_ERROR("[Window] Cannot attach SDL window to the iOS player scene");
                shutdown();
                return false;
            }
#endif
            hidden_ = desc.hidden;
            int ww = 0, wh = 0;
            SDL_GetWindowSize(window_, &ww, &wh);
            width_ = ww > 0 ? uint32_t(ww) : desc.width;
            height_ = wh > 0 ? uint32_t(wh) : desc.height;

            int dw = 0, dh = 0;
            queryDrawableSize(&dw, &dh);
            drawable_width_ = (uint32_t)(dw > 0 ? dw : (int)desc.width);
            drawable_height_ = (uint32_t)(dh > 0 ? dh : (int)desc.height);

            GEN_LOG_INFO("[Window] created '%s' %ux%u (drawable %ux%u) backend=%s",
                         desc.title.c_str(), width_, height_, drawable_width_, drawable_height_,
                         RHI::backendTypeName(desc.backend));
            return true;
        }

        void WindowSystem::shutdown()
        {
            if (window_)
            {
                SDL_DestroyWindow(window_);
                window_ = nullptr;
            }
            if (s_sdl_refcount > 0 && --s_sdl_refcount == 0 && s_sdl_initialized)
            {
                SDL_Quit();
                s_sdl_initialized = false;
            }
        }

        void WindowSystem::queryDrawableSize(int *w, int *h) const
        {
#if defined(__EMSCRIPTEN__)
            // No Vulkan/GL drawable helpers in the web SDL port.  The canvas
            // element's drawing-buffer dimensions mirror the SDL window size
            // (ALLOW_HIGHDPI is intentionally not requested).
            *w = 0;
            *h = 0;
            if (window_) SDL_GetWindowSize(window_, w, h);
            if (*w <= 0 || *h <= 0)
            {
                int cw = 0, ch = 0;
                emscripten_get_canvas_element_size("#canvas", &cw, &ch);
                *w = cw;
                *h = ch;
            }
#else
            *w = 0;
            *h = 0;
            if (!window_) return;
            Uint32 flags = SDL_GetWindowFlags(window_);
            if (flags & SDL_WINDOW_VULKAN)
                SDL_Vulkan_GetDrawableSize(window_, w, h);
            else if (flags & SDL_WINDOW_METAL)
                SDL_Metal_GetDrawableSize(window_, w, h);
            else if (flags & SDL_WINDOW_OPENGL)
                SDL_GL_GetDrawableSize(window_, w, h);
            if (*w <= 0 || *h <= 0) SDL_GetWindowSize(window_, w, h);
#endif
        }

        bool WindowSystem::pollEvents(const std::function<void(const SDL_Event &)> &event_filter)
        {
            SDL_Event event;
            while (SDL_PollEvent(&event))
            {
                if (event_filter) event_filter(event);
                switch (event.type)
                {
                case SDL_QUIT:
                    should_close_ = true;
                    break;
                case SDL_WINDOWEVENT:
                    switch (event.window.event)
                    {
                    case SDL_WINDOWEVENT_SIZE_CHANGED:
                    case SDL_WINDOWEVENT_RESIZED:
                        width_ = (uint32_t)std::max(0, (int)event.window.data1);
                        height_ = (uint32_t)std::max(0, (int)event.window.data2);
                        {
                            int dw = 0, dh = 0;
                            queryDrawableSize(&dw, &dh);
                            if (dw > 0 && dh > 0)
                            {
                                drawable_width_ = (uint32_t)dw;
                                drawable_height_ = (uint32_t)dh;
                            }
                        }
                        resized_ = true;
                        break;
                    case SDL_WINDOWEVENT_DISPLAY_CHANGED:
                    case SDL_WINDOWEVENT_EXPOSED:
                    case SDL_WINDOWEVENT_MAXIMIZED:
                        if (window_)
                        {
                            int ww = 0, wh = 0, dw = 0, dh = 0;
                            SDL_GetWindowSize(window_, &ww, &wh);
                            queryDrawableSize(&dw, &dh);
                            if (ww > 0 && wh > 0) { width_ = (uint32_t)ww; height_ = (uint32_t)wh; }
                            if (dw > 0 && dh > 0 &&
                                ((uint32_t)dw != drawable_width_ || (uint32_t)dh != drawable_height_))
                            {
                                drawable_width_ = (uint32_t)dw;
                                drawable_height_ = (uint32_t)dh;
                                resized_ = true;
                            }
                        }
                        break;
                    case SDL_WINDOWEVENT_CLOSE:
                        should_close_ = true;
                        break;
                    case SDL_WINDOWEVENT_MINIMIZED:
                        minimized_ = true;
                        break;
                    case SDL_WINDOWEVENT_RESTORED:
                        minimized_ = false;
                        if (window_)
                        {
                            int ww = 0, wh = 0, dw = 0, dh = 0;
                            SDL_GetWindowSize(window_, &ww, &wh);
                            queryDrawableSize(&dw, &dh);
                            if (ww > 0 && wh > 0) { width_ = (uint32_t)ww; height_ = (uint32_t)wh; }
                            if (dw > 0 && dh > 0)
                            {
                                drawable_width_ = (uint32_t)dw;
                                drawable_height_ = (uint32_t)dh;
                                resized_ = true;
                            }
                        }
                        break;
                    default: break;
                    }
                    break;
                case SDL_APP_TERMINATING:
#if !defined(GENESIS_MOBILE)
                case SDL_APP_LOWMEMORY:
#endif
                    should_close_ = true;
                    break;
                case SDL_DROPFILE:
                case SDL_DROPTEXT:
                    // Filters copy the payload; SDL transfers its ownership to us.
                    SDL_free(event.drop.file);
                    break;
                default:
                    break;
                }
            }
            return !should_close_;
        }

        void WindowSystem::swapBuffers()
        {
#if defined(__EMSCRIPTEN__)
            // WebGPU presents through wgpuSurfacePresent(); there is no GL
            // context to swap.
            return;
#else
            // Only meaningful for the OpenGL backend; Vulkan, Metal and WebGPU
            // present through the RHI.
            if (window_ && backend_ == RHI::BackendType::OpenGL)
                SDL_GL_SwapWindow(window_);
#endif
        }

        void WindowSystem::refreshDrawableSize()
        {
            if (!window_) return;
            int dw = 0, dh = 0;
            queryDrawableSize(&dw, &dh);
            if (dw > 0 && dh > 0)
            {
                drawable_width_ = (uint32_t)dw;
                drawable_height_ = (uint32_t)dh;
            }
        }

        void WindowSystem::setTitle(const std::string &title)
        {
            if (window_) SDL_SetWindowTitle(window_, title.c_str());
        }

    } // namespace Platform
} // namespace Genesis
