/*
 * Genesis Render - Shared CameraCapture implementation details.
 */
#ifndef __GENESIS_VISION_CAMERA_CAPTURE_PRIVATE_HPP__
#define __GENESIS_VISION_CAMERA_CAPTURE_PRIVATE_HPP__

#include "vision/camera_capture.hpp"

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <vector>

namespace Genesis
{
    namespace Vision
    {
        struct CameraCapture::Impl
        {
            mutable std::mutex mutex;
            std::vector<uint8_t> rgba;
            uint32_t width = 0;
            uint32_t height = 0;
            uint64_t serial = 0;
            uint64_t next_serial = 1; // never resets to 0 across reopens!
            double timestamp = 0.0;
            bool has_new = false;

            bool open = false;
            bool running = false;
            bool live_camera = false;
            bool file_source = false;
            bool test_pattern = false;
            SyntheticPoseMode pose_mode = SyntheticPoseMode::AutoChoreography;
            double synthetic_time = 0.0;
            bool manual_tick_mode = false;
            std::string name;
            std::string file_path;
            CameraConfig config;
            std::chrono::steady_clock::time_point pattern_start = std::chrono::steady_clock::now();
            void *native = nullptr;
        };

        std::vector<CameraDevice> cameraPlatformEnumerate();
        bool cameraPlatformOpen(CameraCapture::Impl *impl, int device_index, const CameraConfig &config,
                                std::string *error);
        void cameraPlatformClose(CameraCapture::Impl *impl);

        void cameraPublish(CameraCapture::Impl *impl, const uint8_t *rgba, uint32_t width, uint32_t height,
                           double timestamp);

    } // namespace Vision
} // namespace Genesis

#endif /* __GENESIS_VISION_CAMERA_CAPTURE_PRIVATE_HPP__ */
