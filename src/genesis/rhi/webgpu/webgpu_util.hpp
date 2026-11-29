/*
 * Genesis Render - WebGPU backend small internal helpers.
 *
 * All vendor variance (header selection, event pumping, callback mode) lives
 * in webgpu_platform.h; this header keeps the string-view helpers and the
 * historical wgPumpUntil name used across the backend.
 */
#ifndef __GENESIS_WEBGPU_UTIL_HPP__
#define __GENESIS_WEBGPU_UTIL_HPP__

#include "rhi/webgpu/webgpu_platform.h"

#include <functional>
#include <string>

namespace Genesis
{
    namespace RHI
    {
        inline WGPUStringView wgStr(const char *s)
        {
            WGPUStringView v{};
            v.data = s;
            v.length = s ? __builtin_strlen(s) : 0;
            return v;
        }

        inline std::string wgStr(const WGPUStringView &v)
        {
            if (!v.data || v.length == 0 || v.length == SIZE_MAX) return std::string();
            return std::string(v.data, v.length);
        }

        // Drives implementation event delivery until `done()` or a bounded wait.
        // wgpu-native pumps its event queue with ProcessEvents + nanosleep; the
        // browser yields to its event loop through emscripten_sleep (Asyncify).
        inline void wgPumpUntil(WGPUInstance instance, const std::function<bool()> &done,
                                 int max_iterations = 120000)
        {
            gsWgpuPumpUntil(instance, done, max_iterations);
        }

    } // namespace RHI
} // namespace Genesis

#endif
