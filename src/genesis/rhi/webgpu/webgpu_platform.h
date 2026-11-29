/*
 * Genesis Render - WebGPU backend: single point of vendor / platform variance.
 *
 * The same RHI translation units build against three WebGPU implementations:
 *
 *   GS_WGPU_NATIVE     wgpu-native v29 fork (desktop).  Ships the standard
 *                      webgpu/webgpu.h plus webgpu/wgpu.h extras: instance
 *                      process-events pumping, "Immediates" (push constants),
 *                      polygon-mode line wireframe and SPIR-V module input.
 *
 *   GS_WGPU_DAWN       Google Dawn native (desktop, Metal/D3D12/Vulkan).  Eats
 *                      WGSL only and has no immediates; push constants use the
 *                      group-3 uniform fallback (see webgpu_device.*).
 *
 *   __EMSCRIPTEN__     emdawnwebgpu port in Emscripten (Chrome/Edge/Firefox
 *                      WebGPU).  Same WGSL/limit profile as Dawn, but the
 *                      instance/adapter/device callbacks are driven by the
 *                      browser event loop and the surface is a <canvas>
 *                      selector.  Waiting yields via emscripten_sleep
 *                      (Asyncify / JSPI) instead of blocking the main thread.
 *
 * GS_WGPU_DAWN is selected with -DGENESIS_WEBGPU_DAWN=ON (which defines the
 * GS_WGPU_DAWN macro); the desktop wgpu-native build defines GS_WGPU_NATIVE.
 * When nothing is defined and we are not on Emscripten, native is assumed so
 * existing build trees keep working unchanged.
 */
#ifndef __GENESIS_WEBGPU_PLATFORM_H__
#define __GENESIS_WEBGPU_PLATFORM_H__

#if defined(__EMSCRIPTEN__)
#ifndef GS_WGPU_EMSCRIPTEN
#define GS_WGPU_EMSCRIPTEN 1
#endif
#ifndef GS_WGPU_FAMILY_DAWN
#define GS_WGPU_FAMILY_DAWN 1 // emdawnwebgpu mirrors Dawn's webgpu.h
#endif
#elif defined(GS_WGPU_DAWN) || defined(GENESIS_WEBGPU_DAWN)
#ifndef GS_WGPU_DAWN
#define GS_WGPU_DAWN 1
#endif
#ifndef GS_WGPU_FAMILY_DAWN
#define GS_WGPU_FAMILY_DAWN 1
#endif
#else
#ifndef GS_WGPU_NATIVE
#define GS_WGPU_NATIVE 1
#endif
#endif

// ---------------------------------------------------------------------------
// Headers
// ---------------------------------------------------------------------------
#if GS_WGPU_NATIVE
#include "webgpu/webgpu.h"
#include "webgpu/wgpu.h" // wgpu-native-only extras (ProcessEvents, Immediates, ...)
#else
// Dawn native and the emdawnwebgpu port both expose the canonical C header.
#include <webgpu/webgpu.h>
#endif

#if GS_WGPU_EMSCRIPTEN
#include <emscripten/emscripten.h>
#include <emscripten/html5.h> // emscripten_set/get_canvas_element_size
#endif

#include <functional>
#include <time.h> // timespec / nanosleep (native event pumping)

namespace Genesis
{
    namespace RHI
    {
        // True when the implementation accepts SPIR-V shader modules directly.
        // Only wgpu-native exposes WGPUShaderSourceSPIRV / the instance feature.
        constexpr bool gsWgpuHasNativeSpirv()
        {
#if GS_WGPU_NATIVE
            return true;
#else
            return false;
#endif
        }

        // True when the native Immediates API (SetImmediates + immediateSize on
        // the pipeline layout) exists in the headers.  The device still checks
        // the runtime WGPUNativeFeature before enabling it.
        constexpr bool gsWgpuHasImmediatesApi()
        {
#if GS_WGPU_NATIVE
            return true;
#else
            return false;
#endif
        }

        // True when WGPUPrimitiveStateExtras / polygonMode line wireframe exists.
        constexpr bool gsWgpuHasPrimitiveExtras()
        {
#if GS_WGPU_NATIVE
            return true;
#else
            return false;
#endif
        }

        // Callback mode used for requestAdapter/Device, popErrorScope, mapAsync
        // and queue work-done.  wgpu-native requires AllowProcessEvents so its
        // manually pumped event queue delivers completions.  Dawn-native and the
        // browser deliver spontaneous callbacks (Dawn from its own threads, the
        // browser from the JS event loop while we yield in emscripten_sleep), so
        // they use AllowSpontaneous and need no vendor-specific ProcessEvents
        // symbol on the pure C API link line.
#if GS_WGPU_NATIVE
#define GS_WGPU_CALLBACK_MODE WGPUCallbackMode_AllowProcessEvents
#else
#define GS_WGPU_CALLBACK_MODE WGPUCallbackMode_AllowSpontaneous
#endif

        // Drives implementation event delivery while waiting for an async op.
        // `done` is polled after every pump/yield.  Guaranteed to return within
        // a bounded wall-clock interval even if the operation never completes.
        inline void gsWgpuPumpUntil(WGPUInstance instance, const std::function<bool()> &done,
                                    int native_max_iterations = 120000)
        {
#if GS_WGPU_EMSCRIPTEN
            (void)instance;
            const double start = emscripten_get_now();
            // Yield to the browser event loop (drains WebGPU promise microtasks
            // and fires the C callbacks).  1ms is fine: most ops resolve in a
            // handful of yields; cap at ~60s to avoid an infinite hang.
            while (!done())
            {
                emscripten_sleep(1);
                if (emscripten_get_now() - start > 60000.0)
                    break;
            }
#else
            struct timespec ts
            {
                0, 2 * 1000 * 1000
            }; // 2 ms
            for (int i = 0; i < native_max_iterations; ++i)
            {
#if GS_WGPU_NATIVE
                wgpuInstanceProcessEvents(instance);
#endif
                if (done && done())
                {
#if GS_WGPU_NATIVE
                    wgpuInstanceProcessEvents(instance);
#endif
                    return;
                }
                nanosleep(&ts, nullptr);
            }
#if GS_WGPU_NATIVE
            wgpuInstanceProcessEvents(instance);
#endif
#endif
        }

        // Vendor label for DeviceInfo.api_version.
        inline const char *gsWgpuVendorTag()
        {
#if GS_WGPU_NATIVE
            return "wgpu-native v29";
#elif GS_WGPU_EMSCRIPTEN
            return "Emscripten emdawnwebgpu / WebGPU";
#elif GS_WGPU_DAWN
            return "Google Dawn (native)";
#else
            return "WebGPU";
#endif
        }

        // Whether the real surface configure/acquire/present swapchain loop is
        // compiled in for this vendor.  Runtime desc_.headless still overrides
        // this so headless tests and screenshot captures always render offscreen.
        constexpr bool gsWgpuHasPresentLoop()
        {
            return true;
        }

    } // namespace RHI
} // namespace Genesis

#endif // __GENESIS_WEBGPU_PLATFORM_H__
