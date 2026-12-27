// Single-image LDR KTX2. The device capabilities select the actual resident format.
#pragma once
#include "rhi/rhi.hpp"
#include <memory>

namespace Genesis { struct ImageData; }

namespace Genesis::Ktx2
{
    using Bytes = std::vector<uint8_t>;
    struct Info
    {
        uint32_t width = 0, height = 0, levels = 0;
        RHI::PixelFormat stored = RHI::PixelFormat::Undefined; // undefined for Basis
        bool srgb = false;
        const char *codec = "";
    };
    struct Texture : Info
    {
        RHI::PixelFormat format = RHI::PixelFormat::Undefined;
        uint32_t first_level = 0; // mip selected from the original container
        Bytes data; // tightly packed, base level first
    };

    bool isContainer(const uint8_t *data, size_t count);
    bool inspect(const Bytes &file, Info &info, std::string &error);
    // srgb = -1 follows the file, 0/1 follows the material slot.
    // The optional per-image limit includes all resident mip levels.
    bool prepare(const Bytes &file, const RHI::DeviceInfo &device, int srgb, Texture &result, std::string &error,
                 uint64_t byteLimit = UINT64_MAX);
    std::shared_ptr<ImageData> preview(const Bytes &file, const std::string &name);
    // On allocation failure the returned texture may start at a smaller mip.
    // Callers must use its dimensions and level count for tracking.
    RHI::RHITexture *upload(RHI::RHIDevice &device, const Texture &texture, const std::string &name);
}
