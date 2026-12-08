/*
 * Genesis Render - Linux camera capture (V4L2).
 *
 * Supports YUYV, RGB24 and MJPEG (decoded through stb_image) capture devices.
 * The code is intentionally small and dependency free (linux/videodev2.h).
 * On machines without a camera the demo falls back to the image / test
 * pattern sources.
 */
#include "vision/camera_capture_private.hpp"

#if GENESIS_PLATFORM_LINUX

#include "external/stb_image.h"

#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace Genesis
{
    namespace Vision
    {
        namespace
        {
            struct V4L2Camera
            {
                int fd = -1;
                std::string path;
                uint32_t width = 0;
                uint32_t height = 0;
                uint32_t pixel_format = 0;
                std::vector<void *> buffers;
                std::vector<size_t> buffer_sizes;
                std::thread thread;
                std::atomic<bool> running{false};
            };

            bool xioctl(int fd, unsigned long request, void *arg)
            {
                int r;
                do
                {
                    r = ioctl(fd, request, arg);
                } while (r == -1 && errno == EINTR);
                return r != -1;
            }

            std::vector<std::string> listVideoDevices()
            {
                std::vector<std::string> paths;
                for (int i = 0; i < 10; ++i)
                {
                    const std::string path = "/dev/video" + std::to_string(i);
                    const int fd = ::open(path.c_str(), O_RDWR | O_NONBLOCK);
                    if (fd < 0) continue;
                    v4l2_capability cap{};
                    if (xioctl(fd, VIDIOC_QUERYCAP, &cap) &&
                        (cap.capabilities & V4L2_CAP_VIDEO_CAPTURE) &&
                        (cap.capabilities & V4L2_CAP_STREAMING))
                        paths.push_back(path);
                    ::close(fd);
                }
                return paths;
            }

            void yuyvToRgba(const uint8_t *src, size_t src_size, uint8_t *dst, uint32_t width, uint32_t height)
            {
                const size_t pixels = (size_t)width * height;
                size_t si = 0;
                for (size_t i = 0; i + 1 < pixels; i += 2)
                {
                    if (si + 4 > src_size) return;
                    const int y0 = src[si + 0];
                    const int u = src[si + 1] - 128;
                    const int y1 = src[si + 2];
                    const int v = src[si + 3] - 128;
                    si += 4;
                    int c = y0 - 16;
                    int d = u;
                    int e = v;
                    int r = (298 * c + 409 * e + 128) >> 8;
                    int g = (298 * c - 100 * d - 208 * e + 128) >> 8;
                    int b = (298 * c + 516 * d + 128) >> 8;
                    dst[i * 4 + 0] = (uint8_t)std::max(0, std::min(255, r));
                    dst[i * 4 + 1] = (uint8_t)std::max(0, std::min(255, g));
                    dst[i * 4 + 2] = (uint8_t)std::max(0, std::min(255, b));
                    dst[i * 4 + 3] = 255;
                    c = y1 - 16;
                    r = (298 * c + 409 * e + 128) >> 8;
                    g = (298 * c - 100 * d - 208 * e + 128) >> 8;
                    b = (298 * c + 516 * d + 128) >> 8;
                    dst[(i + 1) * 4 + 0] = (uint8_t)std::max(0, std::min(255, r));
                    dst[(i + 1) * 4 + 1] = (uint8_t)std::max(0, std::min(255, g));
                    dst[(i + 1) * 4 + 2] = (uint8_t)std::max(0, std::min(255, b));
                    dst[(i + 1) * 4 + 3] = 255;
                }
            }

            void captureLoop(CameraCapture::Impl *impl, V4L2Camera *cam)
            {
                std::vector<uint8_t> rgba;
                while (cam->running.load())
                {
                    pollfd pfd{cam->fd, POLLIN, 0};
                    const int pr = poll(&pfd, 1, 200);
                    if (pr <= 0) continue;
                    v4l2_buffer buf{};
                    buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
                    buf.memory = V4L2_MEMORY_MMAP;
                    if (!xioctl(cam->fd, VIDIOC_DQBUF, &buf)) continue;
                    if (buf.index < cam->buffers.size() && cam->buffers[buf.index])
                    {
                        const uint8_t *data = static_cast<const uint8_t *>(cam->buffers[buf.index]);
                        const size_t size = std::min<size_t>(cam->buffer_sizes[buf.index], buf.bytesused);
                        if (cam->pixel_format == V4L2_PIX_FMT_YUYV)
                        {
                            rgba.resize((size_t)cam->width * cam->height * 4);
                            yuyvToRgba(data, size, rgba.data(), cam->width, cam->height);
                            cameraPublish(impl, rgba.data(), cam->width, cam->height, 0.0);
                        }
                        else if (cam->pixel_format == V4L2_PIX_FMT_RGB24)
                        {
                            rgba.resize((size_t)cam->width * cam->height * 4);
                            const size_t pixels = (size_t)cam->width * cam->height;
                            for (size_t i = 0; i < pixels && i * 3 + 2 < size; ++i)
                            {
                                rgba[i * 4 + 0] = data[i * 3 + 0];
                                rgba[i * 4 + 1] = data[i * 3 + 1];
                                rgba[i * 4 + 2] = data[i * 3 + 2];
                                rgba[i * 4 + 3] = 255;
                            }
                            cameraPublish(impl, rgba.data(), cam->width, cam->height, 0.0);
                        }
                        else if (cam->pixel_format == V4L2_PIX_FMT_MJPEG)
                        {
                            int w = 0, h = 0, c = 0;
                            unsigned char *decoded = stbi_load_from_memory(data, (int)size, &w, &h, &c, 4);
                            if (decoded)
                            {
                                cameraPublish(impl, decoded, (uint32_t)w, (uint32_t)h, 0.0);
                                stbi_image_free(decoded);
                            }
                        }
                    }
                    xioctl(cam->fd, VIDIOC_QBUF, &buf);
                }
            }
        } // namespace

        std::vector<CameraDevice> cameraPlatformEnumerate()
        {
            std::vector<CameraDevice> result;
            const std::vector<std::string> paths = listVideoDevices();
            int index = 0;
            for (const std::string &path : paths)
            {
                CameraDevice info;
                info.index = index++;
                info.name = path;
                const int fd = ::open(path.c_str(), O_RDWR | O_NONBLOCK);
                if (fd >= 0)
                {
                    v4l2_capability cap{};
                    if (xioctl(fd, VIDIOC_QUERYCAP, &cap))
                        info.name = std::string(reinterpret_cast<const char *>(cap.card)) + " (" + path + ")";
                    ::close(fd);
                }
                result.push_back(info);
            }
            return result;
        }

        bool cameraPlatformOpen(CameraCapture::Impl *impl, int device_index, const CameraConfig &config,
                                std::string *error)
        {
            const std::vector<std::string> paths = listVideoDevices();
            if (paths.empty())
            {
                if (error) *error = "no V4L2 video capture device found";
                return false;
            }
            const std::string path = paths[(size_t)std::max(0, std::min(device_index, (int)paths.size() - 1))];
            auto *cam = new V4L2Camera();
            cam->path = path;
            cam->fd = ::open(path.c_str(), O_RDWR | O_NONBLOCK);
            if (cam->fd < 0)
            {
                if (error) *error = "cannot open " + path;
                delete cam;
                return false;
            }

            v4l2_format fmt{};
            fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            fmt.fmt.pix.width = (uint32_t)std::max(16, config.width);
            fmt.fmt.pix.height = (uint32_t)std::max(16, config.height);
            fmt.fmt.pix.field = V4L2_FIELD_NONE;
            const uint32_t candidates[] = {V4L2_PIX_FMT_YUYV, V4L2_PIX_FMT_MJPEG, V4L2_PIX_FMT_RGB24};
            bool configured = false;
            for (uint32_t pix : candidates)
            {
                fmt.fmt.pix.pixelformat = pix;
                if (xioctl(cam->fd, VIDIOC_S_FMT, &fmt))
                {
                    configured = true;
                    break;
                }
            }
            if (!configured)
            {
                if (error) *error = "camera does not support YUYV/MJPEG/RGB24";
                ::close(cam->fd);
                delete cam;
                return false;
            }
            cam->width = fmt.fmt.pix.width;
            cam->height = fmt.fmt.pix.height;
            cam->pixel_format = fmt.fmt.pix.pixelformat;

            v4l2_requestbuffers req{};
            req.count = 4;
            req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            req.memory = V4L2_MEMORY_MMAP;
            if (!xioctl(cam->fd, VIDIOC_REQBUFS, &req) || req.count < 2)
            {
                if (error) *error = "camera buffer allocation failed";
                ::close(cam->fd);
                delete cam;
                return false;
            }
            cam->buffers.resize(req.count, nullptr);
            cam->buffer_sizes.resize(req.count, 0);
            for (uint32_t i = 0; i < req.count; ++i)
            {
                v4l2_buffer buf{};
                buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
                buf.memory = V4L2_MEMORY_MMAP;
                buf.index = i;
                if (!xioctl(cam->fd, VIDIOC_QUERYBUF, &buf))
                {
                    if (error) *error = "camera buffer query failed";
                    ::close(cam->fd);
                    delete cam;
                    return false;
                }
                void *mem = mmap(nullptr, buf.length, PROT_READ | PROT_WRITE, MAP_SHARED, cam->fd, buf.m.offset);
                if (mem == MAP_FAILED)
                {
                    if (error) *error = "camera mmap failed";
                    ::close(cam->fd);
                    delete cam;
                    return false;
                }
                cam->buffers[i] = mem;
                cam->buffer_sizes[i] = buf.length;
                xioctl(cam->fd, VIDIOC_QBUF, &buf);
            }
            v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            if (!xioctl(cam->fd, VIDIOC_STREAMON, &type))
            {
                if (error) *error = "camera stream start failed";
                for (size_t i = 0; i < cam->buffers.size(); ++i)
                    if (cam->buffers[i]) munmap(cam->buffers[i], cam->buffer_sizes[i]);
                ::close(cam->fd);
                delete cam;
                return false;
            }
            cam->running = true;
            cam->thread = std::thread(captureLoop, impl, cam);
            {
                std::lock_guard<std::mutex> lock(impl->mutex);
                impl->name = path + " (" + std::to_string(cam->width) + "x" + std::to_string(cam->height) + ")";
            }
            impl->native = cam;
            return true;
        }

        void cameraPlatformClose(CameraCapture::Impl *impl)
        {
            if (!impl || !impl->native) return;
            auto *cam = static_cast<V4L2Camera *>(impl->native);
            cam->running = false;
            if (cam->thread.joinable()) cam->thread.join();
            if (cam->fd >= 0)
            {
                v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
                xioctl(cam->fd, VIDIOC_STREAMOFF, &type);
                for (size_t i = 0; i < cam->buffers.size(); ++i)
                    if (cam->buffers[i]) munmap(cam->buffers[i], cam->buffer_sizes[i]);
                ::close(cam->fd);
            }
            delete cam;
            impl->native = nullptr;
        }

    } // namespace Vision
} // namespace Genesis

#endif // GENESIS_PLATFORM_LINUX
