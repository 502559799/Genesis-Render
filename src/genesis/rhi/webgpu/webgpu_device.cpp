/*
 * Genesis Render - WebGPU backend: device lifetime, frames, synchronisation,
 * swapchain surface (best effort).
 */
#include "debug/frame_profile.hpp"
#include "rhi/webgpu/webgpu_device.hpp"
#include "rhi/webgpu/webgpu_util.hpp"
#include "rhi/rhi_raytracing.hpp"
#include "foundation_layer/genesis_log.hpp"

#include <algorithm>
#include <cstring>
#include <chrono>
#include <thread>

#if !defined(__APPLE__) && !defined(_WIN32) && !defined(__EMSCRIPTEN__) && !defined(GENESIS_WEBGPU_NO_X11)
#define GENESIS_WEBGPU_X11 1
#include <SDL2/SDL_syswm.h>
#elif defined(__APPLE__) && !GS_WGPU_EMSCRIPTEN
#include <SDL2/SDL.h>
#include <SDL2/SDL_metal.h>
#endif

#if GS_WGPU_EMSCRIPTEN
// The <canvas> selector surface extension ships in the main webgpu.h for
// emdawnwebgpu; some revisions keep it in a separate header, so include it when
// present (the symbols themselves are used in createSwapchain()).
#if defined(__has_include)
#if __has_include(<webgpu/webgpu_emscripten.h>)
#include <webgpu/webgpu_emscripten.h>
#elif __has_include(<webgpu/webgpu_emscripten_surface.h>)
#include <webgpu/webgpu_emscripten_surface.h>
#endif
#endif
#endif

namespace Genesis
{
    namespace RHI
    {
        using namespace Genesis::RHI;

        namespace
        {
            struct AdapterCtx
            {
                bool done = false;
                WGPUAdapter adapter = nullptr;
                std::string message;
            };
            static void onAdapter(WGPURequestAdapterStatus status, WGPUAdapter adapter,
                                  WGPUStringView message, void *u1, void *)
            {
                AdapterCtx *c = static_cast<AdapterCtx *>(u1);
                if (status == WGPURequestAdapterStatus_Success) c->adapter = adapter;
                else c->message = wgStr(message);
                c->done = true;
            }

            struct DeviceCtx
            {
                bool done = false;
                WGPUDevice device = nullptr;
                std::string message;
            };
            static void onDevice(WGPURequestDeviceStatus status, WGPUDevice device,
                                         WGPUStringView message, void *u1, void *)
            {
                DeviceCtx *c = static_cast<DeviceCtx *>(u1);
                if (status == WGPURequestDeviceStatus_Success) c->device = device;
                else c->message = wgStr(message);
                c->done = true;
            }

            struct DoneCtx
            {
                bool done = false;
            };
            static void onWorkDone(WGPUQueueWorkDoneStatus, WGPUStringView, void *u1, void *)
            {
                static_cast<DoneCtx *>(u1)->done = true;
            }

            static void onUncapturedError(WGPUDevice const *, WGPUErrorType type, WGPUStringView msg, void *, void *)
            {
                // Log only: calling WebGPU re-entry APIs from this callback is
                // unsafe (see header docs).  Unlike the wgpu-native default
                // handler we must NOT panic/abort the process.
                GEN_LOG_ERROR("[WebGPU] uncaptured validation error (type %d): %.*s", (int)type,
                              msg.length == SIZE_MAX ? (int)strlen(msg.data ? msg.data : "") : (int)msg.length,
                              msg.data ? msg.data : "");
            }

            static void onDeviceLost(WGPUDevice const *, WGPUDeviceLostReason reason, WGPUStringView msg, void *, void *)
            {
                GEN_LOG_ERROR("[WebGPU] device lost (reason %d): %.*s", (int)reason,
                              msg.length == SIZE_MAX ? (int)strlen(msg.data ? msg.data : "") : (int)msg.length,
                              msg.data ? msg.data : "");
            }
        } // namespace

        //==================================================================
        // Factory
        //==================================================================
        RHIDevice *createWebGPUDevice()
        {
            return new WebGPUDevice();
        }

        WebGPUDevice::WebGPUDevice() {}
        WebGPUDevice::~WebGPUDevice() { shutdown(); }

        //==================================================================
        // Initialisation / shutdown
        //==================================================================
        bool WebGPUDevice::requestAdapterAndDevice()
        {
            // ---- Instance ---------------------------------------------------
            // SPIR-V shader input is a wgpu-native-only instance feature; Dawn
            // and the browser take WGSL, so create a default instance there.
#if GS_WGPU_NATIVE
            std::vector<WGPUInstanceFeatureName> inst_features;
            inst_features.push_back(WGPUInstanceFeatureName_ShaderSourceSPIRV);
            WGPUInstanceDescriptor inst_desc{};
            inst_desc.requiredFeatureCount = (uint32_t)inst_features.size();
            inst_desc.requiredFeatures = inst_features.data();
            instance_ = wgpuCreateInstance(&inst_desc);
            if (!instance_)
            {
                // Older build exposing SPIR-V by default.
                WGPUInstanceDescriptor zero{};
                instance_ = wgpuCreateInstance(&zero);
            }
#else
            instance_ = wgpuCreateInstance(nullptr);
#endif
            if (!instance_)
            {
                GEN_LOG_ERROR("[WebGPU] wgpuCreateInstance failed");
                return false;
            }

            // ---- Adapter ----------------------------------------------------
            // Desktop native builds prefer Vulkan (lavapipe on headless CI); the
            // browser must leave the backend undefined (the UA selects WebGPU).
            auto requestAdapter = [&](WGPUBackendType backend) -> WGPUAdapter {
                WGPURequestAdapterOptions opts{};
                opts.backendType = backend;
                AdapterCtx ctx;
                WGPURequestAdapterCallbackInfo ci{};
                ci.mode = GS_WGPU_CALLBACK_MODE;
                ci.callback = onAdapter;
                ci.userdata1 = &ctx;
                wgpuInstanceRequestAdapter(instance_, &opts, ci);
                wgPumpUntil(instance_, [&] { return ctx.done; });
                if (!ctx.adapter && !ctx.message.empty())
                    GEN_LOG_WARN("[WebGPU] adapter(%d): %s", (int)backend, ctx.message.c_str());
                return ctx.adapter;
            };

#if GS_WGPU_EMSCRIPTEN
            adapter_ = requestAdapter(WGPUBackendType_Undefined);
#elif defined(__APPLE__)
            adapter_ = requestAdapter(WGPUBackendType_Metal);
            if (!adapter_) adapter_ = requestAdapter(WGPUBackendType_Vulkan);
            if (!adapter_) adapter_ = requestAdapter(WGPUBackendType_Undefined);
#else
            adapter_ = requestAdapter(WGPUBackendType_Vulkan);
            if (!adapter_) adapter_ = requestAdapter(WGPUBackendType_Undefined);
#endif
            if (!adapter_)
            {
                GEN_LOG_ERROR("[WebGPU] no compatible GPU adapter");
                return false;
            }

            // ---- Optional native / standard features ----------------------
            std::vector<WGPUFeatureName> wanted;
            auto want = [&](WGPUFeatureName f) -> bool {
                if (wgpuAdapterHasFeature(adapter_, f))
                {
                    wanted.push_back(f);
                    return true;
                }
                return false;
            };
            has_immediates_ = want((WGPUFeatureName)0x00030001 /* WGPUNativeFeature_Immediates */);
            has_line_mode_ = want((WGPUFeatureName)0x00030013 /* PolygonModeLine */);
            has_border_clamp_ = want((WGPUFeatureName)0x00030012 /* AddressModeClampToBorder */);
            info_.supports_astc_ldr = want(WGPUFeatureName_TextureCompressionASTC);
            info_.supports_etc2 = want(WGPUFeatureName_TextureCompressionETC2);
            has_d32s8_ = want(WGPUFeatureName_Depth32FloatStencil8);
            has_float32_filterable_ = want(WGPUFeatureName_Float32Filterable);
            want(WGPUFeatureName_Float32Blendable);
#if GS_WGPU_NATIVE
            timestamp_query_ = want(WGPUFeatureName_TimestampQuery);
#endif

            // Request the adapter's full limit set on wgpu-native so extension
            // limits such as maxImmediateSize are non-zero on the device.  On
            // Dawn / browser we keep default limits: echoing adapter limits can
            // trip on WGPU_LIMIT_U32_UNDEFINED sentinels, and the device limits
            // are queried after creation anyway.
            WGPULimits requested_limits{};
#if GS_WGPU_NATIVE
            if (wgpuAdapterGetLimits(adapter_, &requested_limits) != WGPUStatus_Success)
                memset(&requested_limits, 0, sizeof(requested_limits));
#endif

            // ---- Device -----------------------------------------------------
            WGPUDeviceDescriptor dd{};
            dd.requiredFeatureCount = (uint32_t)wanted.size();
            dd.requiredFeatures = wanted.empty() ? nullptr : wanted.data();
#if GS_WGPU_NATIVE
            dd.requiredLimits = &requested_limits;
#else
            dd.requiredLimits = nullptr;
#endif
            dd.deviceLostCallbackInfo.mode = GS_WGPU_CALLBACK_MODE;
            dd.deviceLostCallbackInfo.callback = onDeviceLost;
            WGPUUncapturedErrorCallbackInfo ue{};
            ue.callback = onUncapturedError;
            dd.uncapturedErrorCallbackInfo = ue;

            DeviceCtx dctx;
            WGPURequestDeviceCallbackInfo dci{};
            dci.mode = GS_WGPU_CALLBACK_MODE;
            dci.callback = onDevice;
            dci.userdata1 = &dctx;
            wgpuAdapterRequestDevice(adapter_, &dd, dci);
            wgPumpUntil(instance_, [&] { return dctx.done; });
            device_ = dctx.device;
            if (!device_)
            {
                GEN_LOG_ERROR("[WebGPU] request device failed: %s", dctx.message.c_str());
                return false;
            }
            queue_ = wgpuDeviceGetQueue(device_);

            if (wgpuDeviceGetLimits(device_, &limits_) != WGPUStatus_Success)
                GEN_LOG_WARN("[WebGPU] wgpuDeviceGetLimits failed; using zero limits");

            WGPUAdapterInfo ainfo{};
            if (wgpuAdapterGetInfo(adapter_, &ainfo) == WGPUStatus_Success)
            {
                info_.device_name = wgStr(ainfo.device);
                if (info_.device_name.empty()) info_.device_name = wgStr(ainfo.description);
                const char *be = "Other";
                switch (ainfo.backendType)
                {
                case WGPUBackendType_Vulkan: be = "Vulkan"; break;
                case WGPUBackendType_Metal: be = "Metal"; break;
                case WGPUBackendType_D3D12: be = "D3D12"; break;
                case WGPUBackendType_OpenGL: be = "OpenGL"; break;
                default: break;
                }
                info_.api_version = std::string(gsWgpuVendorTag()) + " / " + be;
                wgpuAdapterInfoFreeMembers(ainfo);
            }
            if (info_.device_name.empty()) info_.device_name = "WebGPU device";
            return true;
        }

        bool WebGPUDevice::initialize(const DeviceDesc &desc)
        {
            desc_ = desc;
            info_ = DeviceInfo{};
            info_.backend = BackendType::WebGPU;

            if (!requestAdapterAndDevice()) return false;

            // ---- DeviceInfo conventions ------------------------------------
            info_.max_texture_size = limits_.maxTextureDimension2D ? limits_.maxTextureDimension2D : 16384;
            info_.max_uniform_buffer_bindings = 32;
            info_.max_texture_image_units = 32;
            info_.max_uniform_buffer_range = limits_.maxUniformBufferBindingSize
                                                 ? limits_.maxUniformBufferBindingSize
                                                 : 65536;
            info_.min_uniform_buffer_offset_alignment =
                limits_.minUniformBufferOffsetAlignment ? limits_.minUniformBufferOffsetAlignment : 256u;
#if GS_WGPU_NATIVE
            info_.max_push_constant_size = has_immediates_ ? limits_.maxImmediateSize : 0;
#else
            // No native immediates; the group-3 dynamic UBO fallback carries
            // the engine's push block (windowed to kPushWindowBytes per draw).
            info_.max_push_constant_size = kPushWindowBytes;
            push_slot_stride_ = std::max<uint32_t>(info_.min_uniform_buffer_offset_alignment,
                                                   kPushWindowBytes);
            // Round the stride up to a whole multiple of the alignment.
            if (info_.min_uniform_buffer_offset_alignment > 0)
                push_slot_stride_ = (push_slot_stride_ + info_.min_uniform_buffer_offset_alignment - 1) /
                                     info_.min_uniform_buffer_offset_alignment *
                                     info_.min_uniform_buffer_offset_alignment;
#endif
            info_.supports_compute = true;
            info_.max_storage_buffer_range = std::min(limits_.maxStorageBufferBindingSize, limits_.maxBufferSize);
            info_.max_compute_threads_x = std::min(limits_.maxComputeWorkgroupSizeX, limits_.maxComputeInvocationsPerWorkgroup);
            info_.max_compute_storage_buffers = limits_.maxStorageBuffersPerShaderStage;
            // Describe the WebGPU API requested by Genesis, never the underlying
            // Metal, Vulkan or D3D adapter hidden behind that API.
            auto &probes = info_.probes;
            probes.async_compute = {ProbeState::ApiLimited, "WebGPU exposes one default device queue."};
            probes.compute = {ProbeState::Exposed, "WebGPU compute pipeline"};
            probes.acceleration = probes.inline_query = probes.trace_rays = probes.indirect_rays =
                {ProbeState::ApiLimited, "No ray tracing in the WebGPU core profile"};
            probes.mesh = probes.task = {ProbeState::ApiLimited, "WebGPU core exposes vertex and fragment stages"};
            probes.rate_map = {ProbeState::ApiLimited, "No shading rate control in WebGPU core"};
            probes.sparse_2d = {ProbeState::ApiLimited, "No sparse bindings in WebGPU core"};
            info_.supports_indirect_draw = true;
            info_.supports_multi_draw_indirect = false;
            probes.indirect_draw = {ProbeState::Exposed, "WebGPU drawIndirect / drawIndexedIndirect"};
            probes.multi_draw_indirect = {ProbeState::ApiLimited, "WebGPU core dispatches indirect draws individually"};
            info_.supports_geometry_shader = false;   // no WebGPU equivalent
            info_.supports_tessellation = false;       // no WebGPU equivalent
            info_.supports_multisample = true;
            info_.supports_srgb_framebuffer = true;
            info_.clip_depth_zero_to_one = true;       // WebGPU NDC z in [0,1]
            info_.present_row0_top = true;
            info_.depth_format = PixelFormat::D24_UNORM_S8_UINT; // Depth24PlusStencil8 core on Vulkan
            info_.frames_in_flight = 1;

            GEN_LOG_INFO("[WebGPU] device '%s' (%s), align=%llu, maxTex=%u, immediate=%s(%u), d32s8=%d",
                         info_.device_name.c_str(), info_.api_version.c_str(),
                         static_cast<unsigned long long>(info_.min_uniform_buffer_offset_alignment), info_.max_texture_size,
                         has_immediates_ ? "yes" : "no",
#if GS_WGPU_NATIVE
                         limits_.maxImmediateSize,
#else
                         0u,
#endif
                         (int)has_d32s8_);

            createDefaults();

            // Headless devices intentionally ignore the native window even when
            // the test harness supplies a hidden SDL window.  On Emscripten the
            // surface is the fixed "#canvas" selector and needs no native handle.
#if GS_WGPU_EMSCRIPTEN
            if (!desc_.headless)
                createSwapchain(nullptr, desc_.width, desc_.height);
#else
            if (!desc_.headless && desc_.native_window)
                createSwapchain(desc_.native_window, desc_.width, desc_.height);
#endif

            initialized_ = true;
            ray_tracing_ = createSoftwareRayTracing(this);
            return true;
        }

        void WebGPUDevice::destroyDefaults()
        {
            destroyBlitCache();
            if (default_sampler_) wgpuSamplerRelease(default_sampler_);
            if (default_view_2d_) wgpuTextureViewRelease(default_view_2d_);
            if (default_tex_2d_) wgpuTextureRelease(default_tex_2d_);
            if (default_view_cube_) wgpuTextureViewRelease(default_view_cube_);
            if (default_tex_cube_) wgpuTextureRelease(default_tex_cube_);
            if (default_ubo_) wgpuBufferRelease(default_ubo_);
            if (default_ssbo_) wgpuBufferRelease(default_ssbo_);
            // Group-3 push-constant ring.  push_bgl_ is an interned bgl_cache_
            // handle (already released with the cache by shutdown), so only
            // release the bind group and buffer here.
            if (push_bg_) wgpuBindGroupRelease(push_bg_);
            if (push_ring_) wgpuBufferRelease(push_ring_);
            push_bg_ = nullptr;
            push_ring_ = nullptr;
            push_bgl_ = nullptr;
            push_ring_cursor_ = 0;
            default_sampler_ = nullptr;
            default_view_2d_ = nullptr;
            default_tex_2d_ = nullptr;
            default_view_cube_ = nullptr;
            default_tex_cube_ = nullptr;
            default_ubo_ = nullptr;
            default_ssbo_ = nullptr;
        }

        void WebGPUDevice::shutdown()
        {
            if (!device_)
            {
                if (instance_) wgpuInstanceRelease(instance_);
                instance_ = nullptr;
                return;
            }
            waitQueueIdle();
#if GS_WGPU_NATIVE
            recording_.reset();
            for (auto &slot : timers_) slot.reset();
#endif
            delete ray_tracing_;
            ray_tracing_ = nullptr;

            if (frame_command_buffer_)
            {
                // It is registered in command_buffers_ too; just drop the ptr.
                frame_command_buffer_ = nullptr;
            }
            for (auto *c : command_buffers_) delete c;
            command_buffers_.clear();
            for (auto *s : descriptor_sets_) delete s; // destructor releases bind group
            descriptor_sets_.clear();
            // destroyFramebuffer erases from framebuffers_, so drain from the
            // back rather than range-iterating the mutated vector.
            while (!framebuffers_.empty()) destroyFramebuffer(framebuffers_.back());
            framebuffers_.clear();
            for (auto &kv : render_passes_) delete kv.second;
            render_passes_.clear();
            while (!pipelines_.empty()) destroyPipeline(pipelines_.back());
            while (!layouts_.empty()) destroyResourceLayout(layouts_.back());
            while (!shaders_.empty()) destroyShader(shaders_.back());
            while (!samplers_.empty()) destroySampler(samplers_.back());
            while (!textures_.empty()) destroyTexture(textures_.back());
            while (!buffers_.empty()) destroyBuffer(buffers_.back());

            for (auto &kv : bgl_cache_) wgpuBindGroupLayoutRelease(kv.second);
            bgl_cache_.clear();

            destroyDefaults();
            destroySwapchain();

            if (queue_) wgpuQueueRelease(queue_);
            if (device_)
            {
                wgpuDeviceDestroy(device_);
                wgpuDeviceRelease(device_);
            }
            if (adapter_) wgpuAdapterRelease(adapter_);
            if (instance_)
            {
                wgPumpUntil(instance_, [] { return true; }, 4);
                wgpuInstanceRelease(instance_);
            }
            device_ = nullptr;
            adapter_ = nullptr;
            instance_ = nullptr;
            queue_ = nullptr;
            initialized_ = false;
        }

        //==================================================================
        // Synchronisation
        //==================================================================
        void WebGPUDevice::waitQueueIdle()
        {
            GS_PROFILE_SCOPE(Idle);
            if (!queue_ || !instance_) return;
            DoneCtx ctx;
            WGPUQueueWorkDoneCallbackInfo ci{};
            ci.mode = GS_WGPU_CALLBACK_MODE;
            ci.callback = onWorkDone;
            ci.userdata1 = &ctx;
            wgpuQueueOnSubmittedWorkDone(queue_, ci);
            wgPumpUntil(instance_, [&] { return ctx.done; });
#if GS_WGPU_NATIVE
            // Drain outstanding profile copies only during an explicit offline
            // drain/shutdown. Resource waits inside a frame must not do this.
            if (!Profile::current && resolveTimings()) wgpuDevicePoll(device_, true, nullptr);
#endif
        }

        void WebGPUDevice::pushValidationScope()
        {
            if (device_) wgpuDevicePushErrorScope(device_, WGPUErrorFilter_Validation);
        }

        namespace
        {
            struct ScopeCtx
            {
                bool done = false;
                bool error = false;
                std::string message;
            };
            static void onScopePop(WGPUPopErrorScopeStatus, WGPUErrorType type, WGPUStringView msg,
                                   void *u1, void *)
            {
                ScopeCtx *c = static_cast<ScopeCtx *>(u1);
                c->done = true;
                c->error = (type != WGPUErrorType_NoError);
                if (c->error && msg.data && msg.length)
                    c->message.assign(msg.data, msg.length == SIZE_MAX ? strlen(msg.data) : msg.length);
            }
        } // namespace

        bool WebGPUDevice::popValidationScope(const char *what)
        {
            if (!device_ || !instance_) return true;
            ScopeCtx ctx;
            WGPUPopErrorScopeCallbackInfo ci{};
            ci.mode = GS_WGPU_CALLBACK_MODE;
            ci.callback = onScopePop;
            ci.userdata1 = &ctx;
            wgpuDevicePopErrorScope(device_, ci);
            wgPumpUntil(instance_, [&] { return ctx.done; });
            if (ctx.error)
            {
                if (what) GEN_LOG_ERROR("[WebGPU] %s: %s", what, ctx.message.c_str());
                return false;
            }
            return true;
        }

        void WebGPUDevice::submitEncoderAndWait(WGPUCommandEncoder encoder)
        {
            if (!encoder) return;
            WGPUCommandBufferDescriptor cbd{};
            WGPUCommandBuffer cb = wgpuCommandEncoderFinish(encoder, &cbd);
            if (cb)
            {
                wgpuQueueSubmit(queue_, 1, &cb);
                wgpuCommandBufferRelease(cb);
            }
            wgpuCommandEncoderRelease(encoder);
            waitQueueIdle();
        }

        //==================================================================
        // Frame loop (headless: record encoder, finish+submit on endFrame)
        //==================================================================
#if GS_WGPU_NATIVE
        WebGPUDevice::TimerSlot::~TimerSlot()
        {
            if (staging) wgpuBufferRelease(staging);
            if (resolve) wgpuBufferRelease(resolve);
            if (queries) wgpuQuerySetRelease(queries);
        }

        void WebGPUDevice::beginTiming()
        {
            if (timers_[0] && std::any_of(timers_.begin(), timers_.end(), [](const auto &slot) {
                    return slot && slot->result && !slot->result->ready.load();
                }))
            {
                wgpuDevicePoll(device_, false, nullptr);
                resolveTimings();
            }
            if (!Profile::current || !timestamp_query_) return;
            auto &frame = *Profile::current;
            frame.gpu_note = "WebGPU timestamp slots busy";
            for (auto &slot : timers_)
            {
                if (slot && slot->result && !slot->result->ready.load()) continue;
                if (!slot)
                {
                    slot = std::make_shared<TimerSlot>();
                    WGPUQuerySetDescriptor qs{};
                    qs.type = WGPUQueryType_Timestamp;
                    qs.count = 2 * Profile::maxPasses;
                    slot->queries = wgpuDeviceCreateQuerySet(device_, &qs);
                    slot->period = wgpuQueueGetTimestampPeriod(queue_);
                    WGPUBufferDescriptor bd{};
                    bd.size = qs.count * sizeof(uint64_t);
                    bd.usage = WGPUBufferUsage_QueryResolve | WGPUBufferUsage_CopySrc;
                    slot->resolve = wgpuDeviceCreateBuffer(device_, &bd);
                    bd.usage = WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst;
                    slot->staging = wgpuDeviceCreateBuffer(device_, &bd);
                }
                if (!slot->queries || !slot->resolve || !slot->staging || slot->period <= 0)
                {
                    frame.gpu_note = "WebGPU timestamp resources unavailable";
                    return;
                }
                slot->count = 0;
                recording_ = slot;
                frame.gpu = slot->result = std::make_shared<Profile::GPU>();
                frame.gpu_note = "WebGPU raster span (first to last raster pass)";
                return;
            }
        }

        // A callback holds the slot, never the editor or the device. Poll once
        // per frame and skip sampling if all staging buffers are in use.
        void WebGPUDevice::mapTiming(std::shared_ptr<TimerSlot> slot)
        {
            using Handle = std::shared_ptr<TimerSlot>;
            WGPUBufferMapCallbackInfo info{};
            info.mode = GS_WGPU_CALLBACK_MODE;
            info.userdata1 = new Handle(slot);
            info.callback = [](WGPUMapAsyncStatus status, WGPUStringView, void *user, void *) {
                std::unique_ptr<Handle> owner(static_cast<Handle *>(user));
                auto &s = **owner;
                auto result = s.result;
                if (status == WGPUMapAsyncStatus_Success)
                {
                    auto ticks = static_cast<const uint64_t *>(wgpuBufferGetConstMappedRange(
                        s.staging, 0, 2 * s.count * sizeof(uint64_t)));
                    if (ticks)
                    {
                        auto interval = [&](unsigned a, unsigned b) {
                            return ticks[a] && ticks[b] >= ticks[a] ? double(ticks[b] - ticks[a]) * s.period / 1e6 : -1.;
                        };
                        // Raster stages can overlap or start out of order.
                        uint64_t first = ticks[0], last = ticks[1];
                        bool valid = true;
                        for (unsigned i = 0; i < s.count; ++i)
                        {
                            first = std::min(first, ticks[i * 2]);
                            last = std::max(last, ticks[i * 2 + 1]);
                            valid &= ticks[i * 2] != 0 && ticks[i * 2 + 1] >= ticks[i * 2];
                        }
                        if (valid) result->ms = double(last - first) * s.period / 1e6;
                        for (unsigned i = 0; i < s.count; ++i)
                            result->passes[s.indices[i]] = interval(i * 2, i * 2 + 1);
                    }
                    wgpuBufferUnmap(s.staging);
                }
                result->ready.store(true);
            };
            wgpuBufferMapAsync(slot->staging, WGPUMapMode_Read, 0, 2 * slot->count * sizeof(uint64_t), info);
        }

        // The Metal adapter may return the previous slot's last fragment
        // timestamp if resolved before the raster submission completes.
        bool WebGPUDevice::resolveTimings()
        {
            bool copied = false;
            for (auto &slot : timers_)
            {
                if (!slot || !slot->submitted.exchange(false)) continue;
                auto &s = *slot;
                auto encoder = wgpuDeviceCreateCommandEncoder(device_, nullptr);
                wgpuCommandEncoderResolveQuerySet(encoder, s.queries, 0, s.count * 2, s.resolve, 0);
                wgpuCommandEncoderCopyBufferToBuffer(encoder, s.resolve, 0, s.staging, 0, s.count * 2 * sizeof(uint64_t));
                auto copy = wgpuCommandEncoderFinish(encoder, nullptr);
                wgpuCommandEncoderRelease(encoder);
                wgpuQueueSubmit(queue_, 1, &copy);
                wgpuCommandBufferRelease(copy);
                mapTiming(slot);
                copied = true;
            }
            return copied;
        }
#endif

        bool WebGPUDevice::beginFrame()
        {
            if (Profile::current) Profile::current->gpu_note = "WebGPU timestamp-query not enabled on this device";
            if (!initialized_) return false;
#if !GS_WGPU_EMSCRIPTEN
            if (present_enabled_ && !Profile::measure(GS_PROFILE_SITE(Drawable), [&] { return acquireSwapchainImage(); })) return false;
#endif
            ++frame_number_;
            if (!frame_command_buffer_)
                frame_command_buffer_ = static_cast<WebGPUCommandBuffer *>(createCommandBuffer(CommandBufferUsage::RenderFrame));
            frame_command_buffer_->begin(CommandBufferUsage::RenderFrame);
            // New frame: previous frame's writes were already ordered before its
            // queue submit, so ring slots can be handed out from offset 0 again.
            resetPushRing();
#if GS_WGPU_NATIVE
            beginTiming();
#endif
            return true;
        }

        RHICommandBuffer *WebGPUDevice::currentCommandBuffer()
        {
            return (frame_command_buffer_ && frame_command_buffer_->encoder) ? frame_command_buffer_ : nullptr;
        }

        void WebGPUDevice::endFrame()
        {
            if (!frame_command_buffer_) return;
            if (frame_command_buffer_->inside_render_pass) frame_command_buffer_->endRenderPass();
            frame_command_buffer_->closeComputePass();
            if (!frame_command_buffer_->finished && frame_command_buffer_->encoder)
                frame_command_buffer_->end();
            WGPUCommandBuffer cb = frame_command_buffer_->finished;
            if (cb && queue_)
            {
                wgpuQueueSubmit(queue_, 1, &cb);
                wgpuCommandBufferRelease(cb);
            }
#if GS_WGPU_NATIVE
            if (recording_)
            {
                if (cb && queue_ && recording_->count)
                {
                    using Handle = std::shared_ptr<TimerSlot>;
                    WGPUQueueWorkDoneCallbackInfo info{};
                    info.mode = GS_WGPU_CALLBACK_MODE;
                    info.userdata1 = new Handle(recording_);
                    info.callback = [](WGPUQueueWorkDoneStatus status, WGPUStringView, void *user, void *) {
                        std::unique_ptr<Handle> owner(static_cast<Handle *>(user));
                        if (status == WGPUQueueWorkDoneStatus_Success) (*owner)->submitted.store(true);
                        else (*owner)->result->ready.store(true);
                    };
                    wgpuQueueOnSubmittedWorkDone(queue_, info);
                }
                else recording_->result->ready.store(true);
                recording_.reset();
            }
#endif
#if GS_WGPU_EMSCRIPTEN
            // Asyncify may yield while recording the scene. Only acquire the
            // canvas after submission, then queue its copy in the same JS turn.
            if (cb && present_dirty_ && present_color_ && acquireSwapchainImage())
            {
                WGPUCommandEncoderDescriptor desc{};
                WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(device_, &desc);
                WGPUTexelCopyTextureInfo source{}, dest{};
                source.texture = present_color_;
                dest.texture = sc_texture_;
                source.aspect = dest.aspect = WGPUTextureAspect_All;
                const WGPUExtent3D extent{sc_cfg_w_, sc_cfg_h_, 1};
                wgpuCommandEncoderCopyTextureToTexture(encoder, &source, &dest, &extent);
                WGPUCommandBuffer blit = wgpuCommandEncoderFinish(encoder, nullptr);
                wgpuQueueSubmit(queue_, 1, &blit);
                wgpuCommandBufferRelease(blit);
                wgpuCommandEncoderRelease(encoder);
            }
            present_dirty_ = false;
#endif
            // end() transferred encoder ownership into `finished`; drop the
            // stale handle so the next begin() starts from a clean state.
            frame_command_buffer_->finished = nullptr;
            if (present_enabled_)
                Profile::measure(GS_PROFILE_SITE(Present), [&] { finishPresent(); });
            // wgpu-native manages its own frame pacing; no explicit wait.
        }

        void WebGPUDevice::waitIdle() { waitQueueIdle(); }

        void WebGPUDevice::submitAndWait(RHICommandBuffer *cmd)
        {
            WebGPUCommandBuffer *wg = static_cast<WebGPUCommandBuffer *>(cmd);
            if (!wg || !device_) return;
            if (wg->inside_render_pass) wg->endRenderPass();
            wg->closeComputePass();
            if (!wg->finished && wg->encoder) wg->end();
            WGPUCommandBuffer cb = wg->finished;
            if (cb)
            {
                wgpuQueueSubmit(queue_, 1, &cb);
                wgpuCommandBufferRelease(cb);
                wg->finished = nullptr;
            }
            waitQueueIdle();
        }

        //==================================================================
        // Swapchain / surface
        //==================================================================
        RHIRenderPass *WebGPUDevice::swapchainRenderPass()
        {
            return present_enabled_ ? static_cast<RHIRenderPass *>(sc_rp_) : nullptr;
        }

        RHIFramebuffer *WebGPUDevice::currentSwapchainFramebuffer()
        {
            if (!present_enabled_) return nullptr;
#if GS_WGPU_EMSCRIPTEN
            if (sc_need_reconfigure_ || !sc_configured_)
            {
                if (!configureSurface()) return nullptr;
            }
            present_dirty_ = true;
#else
            if (!sc_acquired_) return nullptr;
#endif
            return static_cast<RHIFramebuffer *>(sc_fb_);
        }

        bool WebGPUDevice::configureSurface()
        {
            if (!surface_ || !device_) return false;

            WGPUTextureFormat chosen = WGPUTextureFormat_BGRA8Unorm;
            WGPUSurfaceCapabilities caps{};
            if (wgpuSurfaceGetCapabilities(surface_, adapter_, &caps) == WGPUStatus_Success)
            {
#if GS_WGPU_EMSCRIPTEN
                // emdawnwebgpu puts navigator.gpu.getPreferredCanvasFormat()
                // first. Forcing RGBA on a BGRA canvas costs a copy per frame.
                if (caps.formatCount) chosen = caps.formats[0];
#else
                static const WGPUTextureFormat kPrefs[] = {
                    WGPUTextureFormat_BGRA8Unorm, WGPUTextureFormat_RGBA8Unorm,
                    WGPUTextureFormat_BGRA8UnormSrgb, WGPUTextureFormat_RGBA8UnormSrgb};
                bool found = false;
                for (WGPUTextureFormat p : kPrefs)
                {
                    for (size_t i = 0; i < caps.formatCount; ++i)
                        if (caps.formats[i] == p) { chosen = p; found = true; break; }
                    if (found) break;
                }
                if (!found && caps.formatCount > 0) chosen = caps.formats[0];
#endif
                wgpuSurfaceCapabilitiesFreeMembers(caps);
            }
            sc_wgpu_format_ = chosen;
            swapchain_format_ = wgColorFormatToPixel(chosen);
            const WGPUTextureFormat view_fmt = wgTextureFormat(swapchain_format_);

            WGPUSurfaceConfiguration cfg{};
            cfg.device = device_;
            cfg.format = chosen;
            cfg.usage = WGPUTextureUsage_RenderAttachment;
#if GS_WGPU_EMSCRIPTEN
            cfg.usage |= WGPUTextureUsage_CopyDst;
#endif
            cfg.width = std::max(1u, swapchain_w_);
            cfg.height = std::max(1u, swapchain_h_);
            if (view_fmt != chosen && view_fmt != WGPUTextureFormat_Undefined)
            {
                cfg.viewFormatCount = 1;
                cfg.viewFormats = &view_fmt;
            }
            else
            {
                cfg.viewFormatCount = 0;
                cfg.viewFormats = nullptr;
            }
            cfg.alphaMode = WGPUCompositeAlphaMode_Auto;
            cfg.presentMode = WGPUPresentMode_Fifo;
            wgpuSurfaceConfigure(surface_, &cfg);
            sc_configured_ = true;
            sc_need_reconfigure_ = false;
            sc_cfg_w_ = cfg.width;
            sc_cfg_h_ = cfg.height;

            // Swapchain render pass contract mirrors the Vulkan backend: one
            // color attachment, clear on first load, store for presentation.
            RenderPassDesc rpd;
            rpd.name = "webgpu.swapchain";
            rpd.attachment_count = 1;
            rpd.attachments[0].format = swapchain_format_;
            rpd.attachments[0].load_op = LoadOp::Clear;
            rpd.attachments[0].store_op = StoreOp::Store;
            rpd.attachments[0].initial_layout = TextureLayout::Undefined;
            rpd.attachments[0].final_layout = TextureLayout::PresentSrc;
            rpd.attachments[0].is_depth_stencil = false;

            if (!sc_rp_) sc_rp_ = new WebGPURenderPass();
            sc_rp_->desc_ = rpd;

            if (!sc_fb_)
            {
                sc_fb_ = new WebGPUFramebuffer();
                sc_fb_->fb_name = "webgpu.swapchain_fb";
                sc_fb_->pass_obj = sc_rp_;
                sc_fb_->pass_desc_ = rpd;
                sc_fb_->views.assign(1, nullptr);
                sc_fb_->textures.assign(1, nullptr);
            }
            sc_fb_->w = cfg.width;
            sc_fb_->h = cfg.height;
            sc_fb_->pass_desc_ = rpd;

#if GS_WGPU_EMSCRIPTEN
            if (present_color_view_) wgpuTextureViewRelease(present_color_view_);
            if (present_color_) wgpuTextureRelease(present_color_);
            WGPUTextureDescriptor color{};
            color.dimension = WGPUTextureDimension_2D;
            color.size = {cfg.width, cfg.height, 1};
            color.format = chosen;
            color.mipLevelCount = color.sampleCount = 1;
            color.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc;
            color.viewFormatCount = cfg.viewFormatCount;
            color.viewFormats = cfg.viewFormats;
            present_color_ = wgpuDeviceCreateTexture(device_, &color);
            WGPUTextureViewDescriptor color_view{};
            color_view.format = view_fmt;
            color_view.dimension = WGPUTextureViewDimension_2D;
            color_view.mipLevelCount = color_view.arrayLayerCount = 1;
            color_view.aspect = WGPUTextureAspect_All;
            present_color_view_ = wgpuTextureCreateView(present_color_, &color_view);
            sc_fb_->views[0] = present_color_view_;
#endif
            present_enabled_ = true;
            GEN_LOG_INFO("[WebGPU] surface configured %ux%u fmt=%d", cfg.width, cfg.height, (int)chosen);
            return true;
        }

        void WebGPUDevice::releasePreviousImage()
        {
            // Called past the browser's requestAnimationFrame present boundary
            // (next frame), so the canvas texture is no longer in flight.
            if (sc_prev_view_)
            {
                wgpuTextureViewRelease(sc_prev_view_);
                sc_prev_view_ = nullptr;
            }
            if (sc_prev_texture_)
            {
                wgpuTextureRelease(sc_prev_texture_);
                sc_prev_texture_ = nullptr;
            }
        }

        bool WebGPUDevice::acquireSwapchainImage()
        {
            if (!present_enabled_ || !surface_ || !device_) return false;
            if (sc_acquired_) return sc_view_ != nullptr;

            // Reconfiguring/unconfiguring a canvas surface destroys its current
            // GPUTexture; on the browser the previous frame's command buffer may
            // still be in the queue, so drain it first (Asyncify yields until the
            // work-done callback fires).  Routine proxy release alone does not
            // destroy the texture and needs no stall.
            if (sc_need_reconfigure_)
            {
#if GS_WGPU_EMSCRIPTEN
                waitQueueIdle();
#endif
                releasePreviousImage();
                if (sc_configured_) wgpuSurfaceUnconfigure(surface_);
                sc_configured_ = false;
            }
            else
            {
                releasePreviousImage();
            }

            // Apply a resize requested at the previous frame boundary only now,
            // when no canvas texture is owned by a recording/submitted buffer.
            if (!sc_configured_ && !configureSurface()) return false;

            WGPUSurfaceTexture st{};
            wgpuSurfaceGetCurrentTexture(surface_, &st);
#if GS_WGPU_NATIVE
            const bool occluded = static_cast<uint32_t>(st.status) == WGPUSurfaceGetCurrentTextureStatus_Occluded;
            if (occluded != surface_occluded_)
                GEN_LOG_INFO("[WebGPU] presentation %s", occluded ? "paused (window occluded)" : "resuming");
            surface_occluded_ = occluded;
#endif
            const bool optimal = st.status == WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal;
            const bool suboptimal = st.status == WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal;
            if (!optimal && !suboptimal)
            {
                // A timeout or an occluded window does not invalidate the configuration.
                if (st.texture) wgpuTextureRelease(st.texture);
                if (st.status == WGPUSurfaceGetCurrentTextureStatus_Outdated)
                {
                    sc_configured_ = false;
                    if (surface_) wgpuSurfaceUnconfigure(surface_);
                    configureSurface();
                }
                return false;
            }

            sc_texture_ = st.texture;
            WGPUTextureViewDescriptor vd{};
            vd.format = wgTextureFormat(swapchain_format_);
            vd.dimension = WGPUTextureViewDimension_2D;
            vd.baseMipLevel = 0;
            vd.mipLevelCount = 1;
            vd.baseArrayLayer = 0;
            vd.arrayLayerCount = 1;
            vd.aspect = WGPUTextureAspect_All;
            sc_view_ = wgpuTextureCreateView(sc_texture_, &vd);
            if (!sc_view_)
            {
                if (sc_texture_) wgpuTextureRelease(sc_texture_);
                sc_texture_ = nullptr;
                return false;
            }
#if !GS_WGPU_EMSCRIPTEN
            if (sc_fb_)
            {
                sc_fb_->w = std::max(1u, swapchain_w_);
                sc_fb_->h = std::max(1u, swapchain_h_);
                if (sc_fb_->views.empty()) sc_fb_->views.assign(1, sc_view_);
                else sc_fb_->views[0] = sc_view_;
            }
#endif
            sc_acquired_ = true;
            return true;
        }

        void WebGPUDevice::finishPresent()
        {
            if (!sc_acquired_) return;
#if GS_WGPU_EMSCRIPTEN
            // emdawnwebgpu deliberately aborts wgpuSurfacePresent: the browser
            // presents the current canvas texture automatically when this
            // requestAnimationFrame callback returns.  The texture proxy must
            // stay alive across that boundary, so hand it to "previous" and
            // release it at the start of the next frame (releasePreviousImage).
            if (sc_prev_view_ || sc_prev_texture_) releasePreviousImage(); // safety
            sc_prev_view_ = sc_view_;
            sc_prev_texture_ = sc_texture_;
            sc_view_ = nullptr;
            sc_texture_ = nullptr;
            sc_acquired_ = false;
#else
            // Dawn native: explicit present, then drop our references.  Queue
            // submission internally refs the texture until the work completes.
            if (surface_)
                wgpuSurfacePresent(surface_);
            if (sc_view_)
            {
                wgpuTextureViewRelease(sc_view_);
                sc_view_ = nullptr;
            }
            if (sc_texture_)
            {
                wgpuTextureRelease(sc_texture_);
                sc_texture_ = nullptr;
            }
            if (sc_fb_ && !sc_fb_->views.empty()) sc_fb_->views[0] = nullptr;
            sc_acquired_ = false;
#endif
        }

        void WebGPUDevice::destroyPresentObjects()
        {
            finishPresent();
            releasePreviousImage();
#if GS_WGPU_EMSCRIPTEN
            if (present_color_view_) wgpuTextureViewRelease(present_color_view_);
            if (present_color_) wgpuTextureRelease(present_color_);
            present_color_view_ = nullptr;
            present_color_ = nullptr;
#endif
            if (sc_fb_)
            {
                // Per-frame view is released by finishPresent(); drop the shell.
                sc_fb_->views.clear();
                sc_fb_->textures.clear();
                delete sc_fb_;
                sc_fb_ = nullptr;
            }
            if (sc_rp_)
            {
                delete sc_rp_;
                sc_rp_ = nullptr;
            }
            if (surface_ && sc_configured_)
            {
                wgpuSurfaceUnconfigure(surface_);
                sc_configured_ = false;
            }
            present_enabled_ = false;
            surface_occluded_ = false;
        }

        bool WebGPUDevice::createSwapchain(void *native_window, uint32_t width, uint32_t height)
        {
            if (desc_.headless) return true;
#if !GS_WGPU_EMSCRIPTEN
            if (!native_window) return true;
#endif
            swapchain_w_ = width ? width : desc_.width;
            swapchain_h_ = height ? height : desc_.height;

#if GS_WGPU_EMSCRIPTEN
            {
                // emdawnwebgpu (Dawn v20260423 / emsdk 7.0.x) naming.  Older
                // revisions called this WGPUSurfaceSourceCanvasHTMLSelector_Emscripten
                // with the sType suffix after Selector; the pinned toolchain uses
                // the EmscriptenSurfaceSource infix.
                WGPUEmscriptenSurfaceSourceCanvasHTMLSelector canvas{};
                canvas.chain.sType = WGPUSType_EmscriptenSurfaceSourceCanvasHTMLSelector;
                canvas.selector = wgStr("#canvas");
                WGPUSurfaceDescriptor sd{};
                sd.nextInChain = reinterpret_cast<WGPUChainedStruct *>(&canvas);
                surface_ = wgpuInstanceCreateSurface(instance_, &sd);
                if (!surface_)
                {
                    GEN_LOG_ERROR("[WebGPU] failed to create canvas surface (#canvas)");
                    return true; // non-fatal: engine uses its capture target
                }
                // SDL2 owns the canvas width/height attributes for the window it
                // created; we only size the WebGPU context to the drawable dims
                // reported by the platform layer (and reconfigure on SDL resize).
                configureSurface();
                return true;
            }
#elif defined(GENESIS_WEBGPU_X11) && defined(SDL_VIDEO_DRIVER_X11)
            SDL_SysWMinfo info{};
            SDL_VERSION(&info.version);
            SDL_Window *sdl_window = static_cast<SDL_Window *>(native_window);
            if (SDL_GetWindowWMInfo(sdl_window, &info) && info.subsystem == SDL_SYSWM_X11)
            {
                WGPUSurfaceSourceXlibWindow x11{};
                x11.chain.sType = WGPUSType_SurfaceSourceXlibWindow;
                x11.display = info.info.x11.display;
                x11.window = (uint64_t)info.info.x11.window;
                WGPUSurfaceDescriptor sd{};
                sd.nextInChain = reinterpret_cast<WGPUChainedStruct *>(&x11);
                surface_ = wgpuInstanceCreateSurface(instance_, &sd);
                if (surface_)
                {
                    if (gsWgpuHasPresentLoop())
                    {
                        configureSurface();
                    }
                    else
                    {
                        GEN_LOG_INFO("[WebGPU] X11 surface created (%ux%u); presentation loop is offscreen-capture based",
                                     swapchain_w_, swapchain_h_);
                    }
                    return true;
                }
            }
            GEN_LOG_WARN("[WebGPU] X11 surface creation failed; continuing headless-style (capture target)");
#elif defined(__APPLE__) && !GS_WGPU_EMSCRIPTEN
            SDL_Window *sdl_window = static_cast<SDL_Window *>(native_window);
            metal_view_ = SDL_Metal_CreateView(sdl_window);
            void *metal_layer = metal_view_ ? SDL_Metal_GetLayer(metal_view_) : nullptr;
            if (metal_layer)
            {
                int dw = 0, dh = 0;
                SDL_Metal_GetDrawableSize(sdl_window, &dw, &dh);
                if (dw > 0 && dh > 0)
                {
                    swapchain_w_ = (uint32_t)dw;
                    swapchain_h_ = (uint32_t)dh;
                }
                WGPUSurfaceSourceMetalLayer ml{};
                ml.chain.sType = WGPUSType_SurfaceSourceMetalLayer;
                ml.layer = metal_layer;
                WGPUSurfaceDescriptor sd{};
                sd.nextInChain = reinterpret_cast<WGPUChainedStruct *>(&ml);
                surface_ = wgpuInstanceCreateSurface(instance_, &sd);
                if (surface_)
                {
                    if (gsWgpuHasPresentLoop())
                        configureSurface();
                    return true;
                }
            }
            if (metal_view_)
            {
                SDL_Metal_DestroyView(metal_view_);
                metal_view_ = nullptr;
            }
            GEN_LOG_WARN("[WebGPU] macOS Metal surface creation failed; using capture target");
#else
            GEN_LOG_WARN("[WebGPU] windowed surface unsupported in this build; using capture target");
#endif
            return true; // non-fatal: renderer renders to its offscreen target
        }

        void WebGPUDevice::destroySwapchain()
        {
            destroyPresentObjects();
            if (surface_)
            {
                wgpuSurfaceRelease(surface_);
                surface_ = nullptr;
            }
#if defined(__APPLE__) && !GS_WGPU_EMSCRIPTEN
            if (metal_view_)
            {
                SDL_Metal_DestroyView(metal_view_);
                metal_view_ = nullptr;
            }
#endif
        }

        void WebGPUDevice::resizeSwapchain(uint32_t width, uint32_t height)
        {
            if (width == 0 || height == 0) return;
            if (present_enabled_ && sc_configured_ && sc_cfg_w_ == width && sc_cfg_h_ == height) return;
            swapchain_w_ = width;
            swapchain_h_ = height;
#if GS_WGPU_EMSCRIPTEN
            // Do not touch canvas attributes (SDL owns them) and do not
            // unconfigure immediately: the resize event is polled at frame
            // start, but reconfiguring here could destroy the previous canvas
            // texture still referenced by a submitted buffer.  Apply lazily in
            // acquireSwapchainImage() after a queue drain; ignore duplicate
            // resize events that report the already-configured size.
            if (present_enabled_ &&
                (sc_cfg_w_ != width || sc_cfg_h_ != height || !sc_configured_))
                sc_need_reconfigure_ = true;
#else
            if (present_enabled_ && surface_)
            {
                waitQueueIdle();
                if (sc_acquired_) finishPresent();
                if (sc_configured_)
                {
                    wgpuSurfaceUnconfigure(surface_);
                    sc_configured_ = false;
                }
                configureSurface();
            }
#endif
        }

    } // namespace RHI
} // namespace Genesis
