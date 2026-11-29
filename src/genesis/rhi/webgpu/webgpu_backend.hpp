/*
 * Genesis Render - WebGPU backend entry point.
 *
 * The implementation lives in webgpu_device.cpp / webgpu_command_buffer.cpp
 * and targets the wgpu-native C API (webgpu.h v29+ with the wgpu.h extras).
 * The factory (rhi_factory.cpp) calls createWebGPUDevice() when
 * GENESIS_RHI_WEBGPU=1 and BackendType::WebGPU is requested.
 */
#ifndef __GENESIS_RHI_WEBGPU_BACKEND_HPP__
#define __GENESIS_RHI_WEBGPU_BACKEND_HPP__

#include "rhi/rhi.hpp"

namespace Genesis
{
    namespace RHI
    {
        // Defined by the WebGPU backend implementation.
        RHIDevice *createWebGPUDevice();

    } // namespace RHI
} // namespace Genesis

#endif // __GENESIS_RHI_WEBGPU_BACKEND_HPP__
