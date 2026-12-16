/*
 * Genesis Render - engine profiling abstraction.
 *
 * The engine is instrumented with GS_ZONE_* / GS_FRAME_MARK macros.  When the
 * CMake option GENESIS_ENABLE_TRACY=ON is set these map to Tracy 0.14+ client
 * zones and frame markers; otherwise every macro compiles to nothing, so
 * release/shipping builds carry no tracing overhead and do not require the
 * Tracy headers.
 *
 *   GS_ZONE_SCOPED            - scope zone with the C++ function name
 *   GS_ZONE_N("name")         - scope zone with a compile-time literal name
 *   GS_ZONE_DYNAMIC(name)     - scope zone with a runtime string (FrameGraph
 *                               pass names, CommandBuffer names, ...)
 *   GS_FRAME_MARK             - main frame boundary (one per presented frame)
 *   GS_FRAME_MARK_N("name")   - named frame boundary (e.g. "Render / GPU")
 *   GS_MESSAGE(str, len)      - text message shown in the Tracy timeline
 *   GS_PLOT("name", value)    - scalar plot (draw calls, ms, bytes, ...)
 *
 * Shared frame stages and asynchronous GPU results are routed through
 * debug/frame_profile.hpp. These macros cover additional Tracy-only detail.
 */
#ifndef __GENESIS_DEBUG_PROFILER_HPP__
#define __GENESIS_DEBUG_PROFILER_HPP__

#ifdef GENESIS_ENABLE_TRACY

#include <tracy/Tracy.hpp>
#include <cstring>
#include <string>
#include <type_traits>

namespace Genesis
{
    namespace Debug
    {
        // Overloaded name adapters keep the GS_ZONE_DYNAMIC macro branch-free
        // (an if-constexpr on a concrete type would still type-check the
        // discarded conversion in a non-template scope).
        inline const char *zoneName(const std::string &s, size_t &len)
        {
            len = s.size();
            return s.c_str();
        }
        inline const char *zoneName(const char *s, size_t &len)
        {
            len = s ? std::strlen(s) : 0;
            return s;
        }
    } // namespace Debug
} // namespace Genesis

#define GS_ZONE_SCOPED ZoneScoped
#define GS_ZONE_N(name_literal) ZoneScopedN(name_literal)
// ZoneScoped declares `__tracy_scoped_zone`; ZoneName sets a runtime (dynamic)
// name on it.  `name` may be a std::string, const char* or a char buffer.
#define GS_ZONE_DYNAMIC(name)                                                                                          \
    ZoneScoped;                                                                                                        \
    do {                                                                                                               \
        if (!ZoneIsActive) break;                                                                                      \
        const auto &_gs_name = (name);                                                                                 \
        size_t _gs_len = 0;                                                                                            \
        const char *_gs_n = ::Genesis::Debug::zoneName(_gs_name, _gs_len);                                              \
        if (_gs_n && _gs_len) ZoneName(_gs_n, (uint32_t)_gs_len);                                                      \
    } while (0)

#define GS_FRAME_MARK FrameMark
#define GS_FRAME_MARK_N(name_literal) FrameMarkNamed(name_literal)
#define GS_MESSAGE(text, size) TracyMessage((text), (size))
#define GS_MESSAGE_S(text) TracyMessage((text), std::strlen(text))
#define GS_PLOT(name_literal, value) TracyPlot((name_literal), (value))
#define GS_PLOT_F(name_literal, value) TracyPlot((name_literal), (double)(value))
#define GS_APP_INFO(text, size) TracyAppInfo((text), (size))

namespace Genesis
{
    namespace Debug
    {
        inline void markFrameImage(const void *rgba, int width, int height, int flip = 0)
        {
#ifdef TRACY_HAS_FRAME_IMAGE
            // Tracy accepts a tightly packed RGBA8 frame image.  Most engine
            // capture paths save PNGs directly (see Engine::saveScreenshot);
            // this hook is reserved for live profiler frame-image streaming.
            (void)rgba; (void)width; (void)height; (void)flip;
#endif
        }
    } // namespace Debug
} // namespace Genesis

#else // ---------------- profiling disabled: zero-cost no-ops -------------

#define GS_ZONE_SCOPED do {} while (0)
#define GS_ZONE_N(name_literal) do {} while (0)
#define GS_ZONE_DYNAMIC(name) do {} while (0)
#define GS_FRAME_MARK do {} while (0)
#define GS_FRAME_MARK_N(name_literal) do {} while (0)
#define GS_MESSAGE(text, size) do { (void)(text); (void)(size); } while (0)
#define GS_MESSAGE_S(text) do { (void)(text); } while (0)
#define GS_PLOT(name_literal, value) do { (void)(name_literal); (void)(value); } while (0)
#define GS_PLOT_F(name_literal, value) do { (void)(name_literal); (void)(value); } while (0)
#define GS_APP_INFO(text, size) do { (void)(text); (void)(size); } while (0)

namespace Genesis
{
    namespace Debug
    {
        inline void markFrameImage(const void *, int, int, int = 0) {}
    } // namespace Debug
} // namespace Genesis

#endif // GENESIS_ENABLE_TRACY

#endif // __GENESIS_DEBUG_PROFILER_HPP__
