/*
 * Genesis Render - Asset Pipeline binary container formats & GPU texture bridge
 *
 *  - `.gtex` (Magic "GTEX" v1): multi-layer RGBA8 / RGBA32F container supporting
 *    Texture2D, Texture2DArray, Texture3D, Cubemap, AtlasTexture, Image, and
 *    BitMap (with embedded 1-bit packed mask plane).
 *  - `.gaud.wav`: canonical 16-bit PCM RIFF/WAVE writer for imported audio.
 *  - `createGpuTextureFromGtex`: uploads real Tex2D / Tex2DArray / Tex3D /
 *    TexCube resources across OpenGL, Vulkan, Metal, and WebGPU.
 */
#ifndef __GENESIS_ASSET_FORMATS_HPP__
#define __GENESIS_ASSET_FORMATS_HPP__

#include "assets/asset_types.hpp"
#include "resource/resource_types.hpp"
#include "rhi/rhi.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Genesis
{
    namespace Assets
    {
        struct GtexContainer
        {
            ImportResourceType resource_type = ImportResourceType::Texture2D;
            uint32_t width = 0;
            uint32_t height = 0;
            uint32_t layers = 1;           // 1 for 2D/Atlas/Image/BitMap, N for 2DArray/3D, 6 for Cubemap
            uint32_t channels = 4;         // Stored as 4 (RGBA)
            bool is_hdr = false;
            int32_t color_space = 1;       // -1 = Auto, 0 = Linear, 1 = sRGB
            bool generate_mipmaps = true;
            uint32_t filter_mode = 0;      // 0 = Linear, 1 = Nearest
            uint32_t wrap_mode = 0;        // 0 = Repeat, 1 = ClampToEdge, 2 = MirroredRepeat
            uint32_t preview_layer = 0;

            // Tightly packed slices:
            //   LDR: layers * width * height * 4 bytes
            //   HDR: layers * width * height * 4 floats
            std::vector<uint8_t> rgba8_slices;
            std::vector<float> hdr_slices;

            // Populated when resource_type == ImportResourceType::BitMap
            BitMapData bitmap;

            bool valid() const
            {
                if (width == 0 || height == 0 || layers == 0) return false;
                const size_t texels = (size_t)layers * width * height * 4;
                return is_hdr ? (hdr_slices.size() >= texels) : (rgba8_slices.size() >= texels);
            }
        };

        bool writeGtexFile(const std::string &path, const GtexContainer &container, std::string *error = nullptr);
        bool readGtexFile(const std::string &path, GtexContainer &out, std::string *error = nullptr);

        // Extracts a single slice from `container` as an engine ImageData carrying
        // color-space, mipmap, filter, and wrap overrides.
        std::shared_ptr<ImageData> extractSliceAsImage(const GtexContainer &container,
                                                       uint32_t slice_index,
                                                       const std::string &source_path = "");

        // Creates a native RHI::RHITexture (Tex2D, Tex2DArray, Tex3D, or TexCube)
        // on any backend (GL / Vulkan / Metal / WebGPU) and uploads every slice.
        RHI::RHITexture *createGpuTextureFromGtex(RHI::RHIDevice *device,
                                                  const GtexContainer &container,
                                                  const std::string &debug_name = "imported_gtex");

        // Reads back a single 2D slice / 3D Z-depth slice / cubemap face from GPU memory.
        bool readbackGpuTextureSlice(RHI::RHIDevice *device,
                                     RHI::RHITexture *texture,
                                     uint32_t slice_index,
                                     std::vector<uint8_t> &rgba_out);

        // Writes interleaved stereo or mono 16-bit PCM RIFF/WAVE.
        bool writePcm16WavFile(const std::string &path,
                               const int16_t *interleaved_samples,
                               size_t frame_count,
                               uint32_t channels,
                               uint32_t sample_rate,
                               std::string *error = nullptr);

    } // namespace Assets
} // namespace Genesis

#endif /* __GENESIS_ASSET_FORMATS_HPP__ */
