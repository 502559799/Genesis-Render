#pragma once
#include <cstdint>
#include <memory>
#include <string>

namespace Genesis::Platform
{
    // Compressed APK entries cannot be mapped. In that case return a staged
    // path for the normal package reader, never an unbounded heap buffer.
    std::shared_ptr<const uint8_t> openAndroidBootAsset(size_t &size, std::string &staged);
}
