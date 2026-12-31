/*
 * Genesis Render - Asset Pipeline types & schema implementation
 */
#include "assets/asset_types.hpp"
#include "resource/resource_types.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>

namespace Genesis
{
    namespace Assets
    {
        namespace
        {
            std::string lowerAscii(std::string s)
            {
                for (char &c : s) c = (char)std::tolower((unsigned char)c);
                return s;
            }

            bool endsWithLower(const std::string &s, const char *suffix)
            {
                const std::string ls = lowerAscii(s);
                const std::string suf(suffix);
                return ls.size() >= suf.size() &&
                       ls.compare(ls.size() - suf.size(), suf.size(), suf) == 0;
            }
        } // namespace

        const char *assetMajorClassName(AssetMajorClass cls)
        {
            switch (cls)
            {
            case AssetMajorClass::AnyFile: return "AnyFile";
            case AssetMajorClass::EngineImportable: return "EngineImportable";
            }
            return "AnyFile";
        }

        const char *importResourceTypeId(ImportResourceType type)
        {
            switch (type)
            {
            case ImportResourceType::Keep: return "Keep";
            case ImportResourceType::RawBytes: return "RawBytes";
            case ImportResourceType::TextFile: return "TextFile";
            case ImportResourceType::Texture2D: return "Texture2D";
            case ImportResourceType::Texture2DArray: return "Texture2DArray";
            case ImportResourceType::Texture3D: return "Texture3D";
            case ImportResourceType::Cubemap: return "Cubemap";
            case ImportResourceType::AtlasTexture: return "AtlasTexture";
            case ImportResourceType::Image: return "Image";
            case ImportResourceType::BitMap: return "BitMap";
            case ImportResourceType::Scene3D: return "Scene3D";
            case ImportResourceType::MeshLibrary: return "MeshLibrary";
            case ImportResourceType::AudioStream: return "AudioStream";
            case ImportResourceType::VideoStream: return "VideoStream";
            case ImportResourceType::FontSDF: return "FontSDF";
            case ImportResourceType::JsonScene: return "JsonScene";
            case ImportResourceType::MaterialAsset: return "MaterialAsset";
            case ImportResourceType::AudioBusLayout: return "AudioBusLayout";
            case ImportResourceType::ScriptAsset: return "ScriptAsset";
            case ImportResourceType::ShaderSource: return "ShaderSource";
            case ImportResourceType::GaussianSplat: return "GaussianSplat";
            case ImportResourceType::AssetPackage: return "AssetPackage";
            case ImportResourceType::Ktx2: return "Ktx2";
            case ImportResourceType::SpriteSequence: return "SpriteSequence";
            case ImportResourceType::Count: break;
            }
            return "Keep";
        }

        const char *importResourceTypeDisplayName(ImportResourceType type)
        {
            switch (type)
            {
            case ImportResourceType::Keep: return "Keep File (Passthrough)";
            case ImportResourceType::RawBytes: return "Raw Binary Blob (.graw)";
            case ImportResourceType::TextFile: return "Text Document (.gtxt)";
            case ImportResourceType::Texture2D: return "Texture2D";
            case ImportResourceType::Texture2DArray: return "Texture2DArray (Layered)";
            case ImportResourceType::Texture3D: return "Texture3D (Volume)";
            case ImportResourceType::Cubemap: return "Cubemap (6-Face)";
            case ImportResourceType::AtlasTexture: return "AtlasTexture (Region)";
            case ImportResourceType::Image: return "Image (CPU Pixels)";
            case ImportResourceType::BitMap: return "BitMap (1-Bit Mask)";
            case ImportResourceType::Scene3D: return "3D Scene / Character";
            case ImportResourceType::MeshLibrary: return "MeshLibrary (Geometry Only)";
            case ImportResourceType::AudioStream: return "AudioStream (WAV/MP3)";
            case ImportResourceType::VideoStream: return "VideoStream (Media)";
            case ImportResourceType::FontSDF: return "Font (SDF Atlas)";
            case ImportResourceType::JsonScene: return "Declarative JSON Scene";
            case ImportResourceType::MaterialAsset: return "Material Definition";
            case ImportResourceType::AudioBusLayout: return "Audio Bus Layout";
            case ImportResourceType::ScriptAsset: return "Script (Lua / JS)";
            case ImportResourceType::ShaderSource: return "Shader Source";
            case ImportResourceType::GaussianSplat: return "3D Gaussian Splat";
            case ImportResourceType::AssetPackage: return "Genesis Asset Package (.gpkg)";
            case ImportResourceType::Ktx2: return "KTX2 / GPU Texture";
            case ImportResourceType::SpriteSequence: return "Sprite Sequence / Frame Animation";
            case ImportResourceType::Count: break;
            }
            return "Keep File (Passthrough)";
        }

        bool parseImportResourceType(const std::string &id_or_name, ImportResourceType &out)
        {
            const std::string key = lowerAscii(id_or_name);
            for (uint32_t i = 0; i < (uint32_t)ImportResourceType::Count; ++i)
            {
                const auto t = (ImportResourceType)i;
                if (key == lowerAscii(importResourceTypeId(t)) ||
                    key == lowerAscii(importResourceTypeDisplayName(t)))
                {
                    out = t;
                    return true;
                }
            }
            // Common Godot / friendly aliases
            if (key == "passthrough" || key == "raw" || key == "any") { out = ImportResourceType::Keep; return true; }
            if (key == "binary" || key == "bytes") { out = ImportResourceType::RawBytes; return true; }
            if (key == "text" || key == "txt") { out = ImportResourceType::TextFile; return true; }
            if (key == "texture" || key == "tex2d" || key == "2d") { out = ImportResourceType::Texture2D; return true; }
            if (key == "2darray" || key == "tex2darray" || key == "texture_2d_array")
            {
                out = ImportResourceType::Texture2DArray;
                return true;
            }
            if (key == "3d" || key == "tex3d" || key == "texture_3d" || key == "volume")
            {
                out = ImportResourceType::Texture3D;
                return true;
            }
            if (key == "cube" || key == "texcube") { out = ImportResourceType::Cubemap; return true; }
            if (key == "atlas" || key == "atlas_texture") { out = ImportResourceType::AtlasTexture; return true; }
            if (key == "bitmap" || key == "bit_map" || key == "mask") { out = ImportResourceType::BitMap; return true; }
            if (key == "scene" || key == "model" || key == "gltf" || key == "glb")
            {
                out = ImportResourceType::Scene3D;
                return true;
            }
            if (key == "mesh" || key == "mesh_library") { out = ImportResourceType::MeshLibrary; return true; }
            if (key == "audio" || key == "wav" || key == "mp3") { out = ImportResourceType::AudioStream; return true; }
            if (key == "video" || key == "media" || key == "mp4") { out = ImportResourceType::VideoStream; return true; }
            if (key == "sprite_sequence" || key == "sprites" || key == "sequence" ||
                key == "frames" || key == "frame_animation" || key == "sequence_frames" ||
                key == "sprite_animation" || key == "sprite_atlas")
            {
                out = ImportResourceType::SpriteSequence;
                return true;
            }
            if (key == "font" || key == "ttf" || key == "otf") { out = ImportResourceType::FontSDF; return true; }
            if (key == "script" || key == "lua" || key == "js") { out = ImportResourceType::ScriptAsset; return true; }
            if (key == "shader") { out = ImportResourceType::ShaderSource; return true; }
            return false;
        }

        AssetMajorClass majorClassForType(ImportResourceType type)
        {
            switch (type)
            {
            case ImportResourceType::Keep:
            case ImportResourceType::RawBytes:
            case ImportResourceType::TextFile:
                return AssetMajorClass::AnyFile;
            default:
                return AssetMajorClass::EngineImportable;
            }
        }

        bool isImageImportType(ImportResourceType type)
        {
            switch (type)
            {
            case ImportResourceType::Texture2D:
            case ImportResourceType::Texture2DArray:
            case ImportResourceType::Texture3D:
            case ImportResourceType::Cubemap:
            case ImportResourceType::AtlasTexture:
            case ImportResourceType::Image:
            case ImportResourceType::BitMap:
            case ImportResourceType::SpriteSequence:
                return true;
            default:
                return false;
            }
        }

        bool isModelImportType(ImportResourceType type)
        {
            return type == ImportResourceType::Scene3D || type == ImportResourceType::MeshLibrary;
        }

        ImportResourceType defaultImportTypeForPath(const std::string &path)
        {
            const std::string ext = ResourceIO::pathExtension(path);
            const std::string fname = lowerAscii(ResourceIO::pathFilename(path));

            if (ext == "ktx2") return ImportResourceType::Ktx2;
            if (ext == "png" || ext == "jpg" || ext == "jpeg" || ext == "tga" || ext == "bmp" || ext == "hdr")
                return ImportResourceType::Texture2D;

            if (ext == "gltf" || ext == "glb" || ext == "fbx" || ext == "obj")
                return ImportResourceType::Scene3D;

            if (ext == "wav" || ext == "mp3")
                return ImportResourceType::AudioStream;

            if (ext == "mp4" || ext == "mov" || ext == "mkv" || ext == "webm" || ext == "avi" ||
                ext == "h264" || ext == "m4v" || ext == "mpeg" || ext == "mpg" || ext == "ogv" ||
                ext == "flv" || ext == "gif")
                return ImportResourceType::VideoStream;

            if (ext == "ttf" || ext == "otf")
                return ImportResourceType::FontSDF;

            if (ext == "json" &&
                (endsWithLower(fname, ".sprite.json") || endsWithLower(fname, ".sprites.json") ||
                 endsWithLower(fname, ".seq.json") || endsWithLower(fname, ".sequence.json") ||
                 endsWithLower(fname, ".frames.json") || endsWithLower(fname, ".sprite_sequence.json")))
                return ImportResourceType::SpriteSequence;

            if (endsWithLower(fname, ".scene.json"))
                return ImportResourceType::JsonScene;
            if (endsWithLower(fname, ".material.json") || endsWithLower(fname, ".mat.json"))
                return ImportResourceType::MaterialAsset;
            if ((fname.find("bus_layout") != std::string::npos && ext == "json") || endsWithLower(fname, ".bus.json"))
                return ImportResourceType::AudioBusLayout;

            if (ext == "lua" || ext == "js")
                return ImportResourceType::ScriptAsset;

            if (ext == "vert" || ext == "frag" || ext == "comp" || ext == "glsl" || ext == "wgsl" || ext == "metal")
                return ImportResourceType::ShaderSource;

            if (ext == "ply" || ext == "splat" || ext == "spz")
                return ImportResourceType::GaussianSplat;

            if (ext == "gpkg")
                return ImportResourceType::AssetPackage;

            if (ext == "txt" || ext == "md" || ext == "csv" || ext == "ini" || ext == "cfg" || ext == "yaml" ||
                ext == "yml" || ext == "xml" || ext == "json" || ext == "mtl")
                return ImportResourceType::TextFile;

            // Any unknown / arbitrary binary extension (.bin, .tflite, .dat, .foo, extensionless, etc.)
            return ImportResourceType::Keep;
        }

        std::vector<ImportResourceType> compatibleImportTypesForPath(const std::string &path)
        {
            const std::string ext = ResourceIO::pathExtension(path);
            const ImportResourceType primary = defaultImportTypeForPath(path);
            std::vector<ImportResourceType> list;

            auto pushUnique = [&](ImportResourceType t)
            {
                if (std::find(list.begin(), list.end(), t) == list.end())
                    list.push_back(t);
            };

            if (ext == "png" || ext == "jpg" || ext == "jpeg" || ext == "tga" || ext == "bmp" || ext == "hdr")
            {
                pushUnique(ImportResourceType::Texture2D);
                pushUnique(ImportResourceType::Texture2DArray);
                pushUnique(ImportResourceType::Texture3D);
                pushUnique(ImportResourceType::Cubemap);
                pushUnique(ImportResourceType::AtlasTexture);
                pushUnique(ImportResourceType::Image);
                pushUnique(ImportResourceType::BitMap);
                pushUnique(ImportResourceType::SpriteSequence);
            }
            else if (ext == "gltf" || ext == "glb" || ext == "fbx" || ext == "obj")
            {
                pushUnique(ImportResourceType::Scene3D);
                pushUnique(ImportResourceType::MeshLibrary);
            }
            else
            {
                pushUnique(primary);
            }

            // Every file in the project can also be imported as AnyFile variants (Godot "Keep File" / Raw / Text)
            pushUnique(ImportResourceType::Keep);
            pushUnique(ImportResourceType::RawBytes);
            pushUnique(ImportResourceType::TextFile);
            return list;
        }

        const char *importStateName(ImportState state)
        {
            switch (state)
            {
            case ImportState::Unimported: return "Default (Ready)";
            case ImportState::UpToDate: return "Imported";
            case ImportState::Dirty: return "Needs Reimport";
            case ImportState::Failed: return "Failed";
            case ImportState::Passthrough: return "Passthrough";
            }
            return "Ready";
        }

        size_t BitMapData::trueBitCount() const
        {
            size_t total = 0;
            const size_t n = (size_t)width * height;
            for (size_t i = 0; i < n; ++i)
            {
                const size_t b = i >> 3;
                if (b < bits.size() && ((bits[b] >> (i & 7)) & 1u)) ++total;
            }
            return total;
        }

        //======================================================================
        // Parameter Schemas
        //======================================================================
        namespace
        {
            ImportParamSpec makeBool(const char *key, const char *label, const char *group, bool def, const char *tip = "")
            {
                ImportParamSpec s;
                s.key = key;
                s.label = label;
                s.group = group;
                s.kind = ImportParamKind::Bool;
                s.default_value = def;
                s.tooltip = tip;
                return s;
            }

            ImportParamSpec makeInt(const char *key, const char *label, const char *group, int def, int lo, int hi, const char *tip = "")
            {
                ImportParamSpec s;
                s.key = key;
                s.label = label;
                s.group = group;
                s.kind = ImportParamKind::Int;
                s.default_value = def;
                s.min_value = lo;
                s.max_value = hi;
                s.tooltip = tip;
                return s;
            }

            ImportParamSpec makeFloat(const char *key, const char *label, const char *group, double def, double lo, double hi, const char *tip = "")
            {
                ImportParamSpec s;
                s.key = key;
                s.label = label;
                s.group = group;
                s.kind = ImportParamKind::Float;
                s.default_value = def;
                s.min_value = lo;
                s.max_value = hi;
                s.tooltip = tip;
                return s;
            }

            ImportParamSpec makeEnum(const char *key, const char *label, const char *group, int def,
                                     std::vector<std::string> opts, const char *tip = "")
            {
                ImportParamSpec s;
                s.key = key;
                s.label = label;
                s.group = group;
                s.kind = ImportParamKind::Enum;
                s.default_value = def;
                s.min_value = 0;
                s.max_value = opts.empty() ? 0 : (double)(opts.size() - 1);
                s.enum_options = std::move(opts);
                s.tooltip = tip;
                return s;
            }

            std::vector<ImportParamSpec> buildSchema(ImportResourceType type)
            {
                std::vector<ImportParamSpec> s;
                switch (type)
                {
                case ImportResourceType::Keep:
                    break;

                case ImportResourceType::RawBytes:
                    s.push_back(makeInt("max_bytes", "Max Bytes (0 = Unlimited)", "Binary", 0, 0, 1073741824,
                                        "Optional byte cap when staging a binary blob"));
                    break;

                case ImportResourceType::TextFile:
                case ImportResourceType::ScriptAsset:
                case ImportResourceType::ShaderSource:
                    s.push_back(makeBool("strip_utf8_bom", "Strip UTF-8 BOM", "Text", true,
                                         "Remove leading EF BB BF byte-order mark on import"));
                    s.push_back(makeBool("normalize_lf", "Normalize CRLF to LF", "Text", true,
                                         "Convert Windows CRLF/CR line endings into Unix LF"));
                    s.push_back(makeBool("trim_trailing_whitespace", "Trim Trailing Whitespace", "Text", false,
                                         "Strip trailing spaces/tabs at end of lines"));
                    break;

                case ImportResourceType::Texture2D:
                    s.push_back(makeEnum("color_space", "Color Space", "Color", 0,
                                         {"Auto (Slot Default)", "sRGB", "Linear"},
                                         "Controls GPU SRGB vs UNORM format selection"));
                    s.push_back(makeBool("srgb", "Force sRGB Transfer", "Color", true,
                                         "When enabled (or Color Space != Linear), uploads as RGBA8_SRGB; when disabled, forces RGBA8_UNORM"));
                    s.push_back(makeBool("invert_color", "Invert RGB", "Color", false,
                                         "Invert RGB channels at import time"));
                    s.push_back(makeBool("premultiply_alpha", "Premultiply Alpha", "Color", false,
                                         "Multiply RGB channels by Alpha on import"));
                    s.push_back(makeBool("mipmaps", "Generate Mipmaps", "Sampling", true,
                                         "Generate full GPU mipmap chain"));
                    s.push_back(makeEnum("filter", "Filter Mode", "Sampling", 0, {"Linear", "Nearest"},
                                         "Magnification & minification texel filter"));
                    s.push_back(makeEnum("wrap", "Wrap / Repeat", "Sampling", 0,
                                         {"Repeat", "ClampToEdge", "MirroredRepeat"},
                                         "UV addressing mode"));
                    s.push_back(makeInt("size_limit", "Size Limit (0 = Full)", "Process", 0, 0, 8192,
                                        "Clamp longest dimension to at most this many pixels (0 keeps original size)"));
                    s.push_back(makeBool("flip_y", "Flip Vertically", "Process", false,
                                         "Mirror rows vertically during import"));
                    break;

                case ImportResourceType::Texture2DArray:
                case ImportResourceType::Texture3D:
                    s.push_back(makeInt("h_slices", "Horizontal Slices", "Slices", 2, 1, 64,
                                        "Number of columns in the source sprite/volume sheet"));
                    s.push_back(makeInt("v_slices", "Vertical Slices", "Slices", 2, 1, 64,
                                        "Number of rows in the source sprite/volume sheet"));
                    s.push_back(makeInt("preview_layer", "Preview / 2D Fallback Slice", "Slices", 0, 0, 4095,
                                        "Slice index displayed in 2D material previews"));
                    s.push_back(makeBool("srgb", "sRGB Color Space", "Sampling", true,
                                         "Upload slices as RGBA8_SRGB (true) or RGBA8_UNORM (false)"));
                    s.push_back(makeBool("mipmaps", "Generate Mipmaps", "Sampling", false,
                                         "Enable mipmaps for layered/3D textures"));
                    s.push_back(makeEnum("filter", "Filter Mode", "Sampling", 0, {"Linear", "Nearest"}));
                    s.push_back(makeEnum("wrap", "Wrap Mode", "Sampling", 1,
                                         {"Repeat", "ClampToEdge", "MirroredRepeat"}));
                    s.push_back(makeInt("size_limit", "Per-Slice Size Limit (0 = Full)", "Process", 0, 0, 4096));
                    s.push_back(makeBool("flip_y", "Flip Slice Vertically", "Process", false));
                    break;

                case ImportResourceType::Cubemap:
                    s.push_back(makeInt("face_size", "Cubemap Face Size", "Cubemap", 128, 16, 2048,
                                        "Resolution of each of the 6 cubemap faces"));
                    s.push_back(makeBool("srgb", "sRGB Color Space", "Cubemap", true));
                    s.push_back(makeInt("preview_face", "Preview Face (0..5)", "Cubemap", 4, 0, 5,
                                        "+X, -X, +Y, -Y, +Z, -Z"));
                    break;

                case ImportResourceType::AtlasTexture:
                    s.push_back(makeInt("region_x", "Region X (px)", "Atlas Region", 0, 0, 8192));
                    s.push_back(makeInt("region_y", "Region Y (px)", "Atlas Region", 0, 0, 8192));
                    s.push_back(makeInt("region_w", "Region Width (0 = Full)", "Atlas Region", 0, 0, 8192));
                    s.push_back(makeInt("region_h", "Region Height (0 = Full)", "Atlas Region", 0, 0, 8192));
                    s.push_back(makeInt("margin", "Padding Margin (px)", "Atlas Region", 0, 0, 256));
                    s.push_back(makeBool("trim_alpha", "Auto-Trim Transparent Border", "Atlas Region", false));
                    s.push_back(makeBool("srgb", "sRGB Color Space", "Sampling", true));
                    s.push_back(makeBool("mipmaps", "Generate Mipmaps", "Sampling", false));
                    s.push_back(makeEnum("filter", "Filter Mode", "Sampling", 0, {"Linear", "Nearest"}));
                    break;

                case ImportResourceType::Image:
                    s.push_back(makeInt("size_limit", "Size Limit (0 = Full)", "Image", 0, 0, 8192));
                    s.push_back(makeBool("force_grayscale", "Convert to Grayscale", "Image", false));
                    s.push_back(makeBool("flip_x", "Flip Horizontally", "Image", false));
                    s.push_back(makeBool("flip_y", "Flip Vertically", "Image", false));
                    s.push_back(makeBool("invert_color", "Invert RGB", "Image", false));
                    break;

                case ImportResourceType::BitMap:
                    s.push_back(makeFloat("threshold", "Threshold (0..1)", "BitMap", 0.5, 0.0, 1.0,
                                          "Cutoff above which a pixel sets bit = 1"));
                    s.push_back(makeEnum("channel_source", "Source Signal", "BitMap", 0,
                                         {"Alpha (Fallback Luminance)", "Luminance", "Red Channel"},
                                         "Channel evaluated against threshold"));
                    s.push_back(makeBool("invert_bits", "Invert Mask Bits", "BitMap", false));
                    s.push_back(makeInt("size_limit", "Size Limit (0 = Full)", "BitMap", 0, 0, 4096));
                    break;

                case ImportResourceType::Scene3D:
                case ImportResourceType::MeshLibrary:
                    s.push_back(makeFloat("root_scale", "Root Scale", "Nodes", 1.0, 0.001, 1000.0,
                                          "Uniform scale applied via synthetic import root (preserves skinning & bind pose)"));
                    s.push_back(makeBool("import_animations", "Import Animations", "Animation",
                                         type == ImportResourceType::Scene3D,
                                         "Include skeletal/node animation clips"));
                    s.push_back(makeFloat("animation_fps", "Animation Bake FPS", "Animation", 30.0, 1.0, 240.0));
                    s.push_back(makeBool("import_skins", "Import Skins", "Nodes",
                                         type == ImportResourceType::Scene3D,
                                         "Include glTF/FBX joint skins"));
                    s.push_back(makeBool("import_materials", "Import Materials", "Materials", true,
                                         "Import embedded/referenced PBR materials"));
                    s.push_back(makeBool("flip_uvs", "Flip UV.y", "Meshes", false));
                    s.push_back(makeBool("generate_normals", "Recalculate Smooth Normals", "Meshes", false));
                    s.push_back(makeBool("generate_tangents", "Ensure Tangents", "Meshes", true));
                    s.push_back(makeBool("create_physics_trimesh", "Tag Physics Collider Hint", "Physics", false));
                    break;

                case ImportResourceType::AudioStream:
                    s.push_back(makeBool("force_mono", "Force Mono Downmix", "Format", false));
                    s.push_back(makeInt("sample_rate", "Target Sample Rate (0 = Source)", "Format", 0, 0, 96000));
                    s.push_back(makeFloat("trim_begin_sec", "Trim Start (sec)", "Edit", 0.0, 0.0, 3600.0,
                                          "Sub-millisecond accurate start trim in seconds"));
                    s.push_back(makeFloat("trim_end_sec", "Trim End (0 = Full, sec)", "Edit", 0.0, 0.0, 3600.0,
                                          "End timestamp in seconds (0 keeps full length)"));
                    s.push_back(makeBool("normalize", "Peak Normalize (0 dBFS)", "DSP", false));
                    s.push_back(makeFloat("gain_db", "Gain Offset (dB)", "DSP", 0.0, -36.0, 24.0));
                    s.push_back(makeEnum("loop_mode", "Loop Mode", "Loop", 0,
                                         {"Disabled", "Forward", "PingPong"}));
                    break;

                case ImportResourceType::VideoStream:
                    s.push_back(makeBool("loop", "Loop Playback", "Playback", true));
                    s.push_back(makeBool("audio_track", "Enable Audio Track", "Playback", true));
                    s.push_back(makeFloat("playback_speed", "Default Speed", "Playback", 1.0, 0.1, 4.0));
                    s.push_back(makeBool("extract_poster", "Bake Poster Thumbnail", "Preview", true));
                    s.push_back(makeInt("poster_max_size", "Poster Max Size (px)", "Preview", 256, 32, 1024));
                    break;

                case ImportResourceType::SpriteSequence:
                    s.push_back(makeInt("columns", "Atlas Columns (0 = manifest/auto)", "Sequence", 0, 0, 64));
                    s.push_back(makeInt("rows", "Atlas Rows (0 = manifest/auto)", "Sequence", 0, 0, 64));
                    s.push_back(makeFloat("fps", "FPS (0 = manifest)", "Sequence", 0.0, 0.0, 240.0,
                                          "Used for frames without an explicit duration. Defaults to 12 FPS."));
                    s.push_back(makeEnum("loop_mode", "Playback", "Sequence", 0, {"Manifest", "Loop", "Once"}));
                    s.push_back(makeInt("padding", "Cell Padding (px)", "Sequence", 0, 0, 64,
                                        "0 uses the manifest. Extrude loose frames or inset prepacked grid cells."));
                    s.push_back(makeBool("trim_alpha", "Trim Transparent Borders", "Loose Frames", false));
                    s.push_back(makeInt("size_limit", "Max Cell Size (0 = Full)", "Loose Frames", 0, 0, 4096));
                    s.push_back(makeBool("flip_y", "Flip Vertically", "Loose Frames", false));
                    s.push_back(makeBool("srgb", "sRGB Color Space", "Sampling", true));
                    s.push_back(makeEnum("filter", "Filter Mode", "Sampling", 0, {"Linear", "Nearest"}));
                    break;

                case ImportResourceType::FontSDF:
                    s.push_back(makeInt("atlas_size", "SDF Atlas Resolution", "Font", 1024, 256, 4096));
                    s.push_back(makeFloat("glyph_pixels", "Glyph Raster Size (px)", "Font", 56.0, 16.0, 128.0));
                    s.push_back(makeBool("apply_to_renderer", "Hot-Apply to Active Renderer", "Font", false,
                                         "Automatically switch RenderSystem's SDF font when reimported"));
                    break;

                case ImportResourceType::JsonScene:
                case ImportResourceType::MaterialAsset:
                case ImportResourceType::AudioBusLayout:
                    s.push_back(makeBool("validate_references", "Validate Referenced Files", "Validation", true));
                    s.push_back(makeBool("minify_json", "Minify Staged JSON", "Validation", false));
                    break;

                case ImportResourceType::GaussianSplat:
                    s.push_back(makeFloat("scale_multiplier", "Point Scale Multiplier", "Splat", 1.0, 0.01, 100.0));
                    s.push_back(makeInt("max_splats", "Max Splats (0 = Unlimited)", "Splat", 0, 0, 5000000));
                    break;

                case ImportResourceType::AssetPackage:
                    s.push_back(makeBool("verify_toc", "Verify Package TOC", "Package", true));
                    break;

                case ImportResourceType::Ktx2:
                case ImportResourceType::Count:
                    break;
                }
                return s;
            }
        } // namespace

        const std::vector<ImportParamSpec> &importParamSchema(ImportResourceType type)
        {
            static std::vector<ImportParamSpec> tables[(size_t)ImportResourceType::Count];
            static bool initialized = false;
            if (!initialized)
            {
                for (size_t i = 0; i < (size_t)ImportResourceType::Count; ++i)
                    tables[i] = buildSchema((ImportResourceType)i);
                initialized = true;
            }
            const size_t idx = (size_t)type < (size_t)ImportResourceType::Count ? (size_t)type : 0;
            return tables[idx];
        }

        nlohmann::json builtInDefaultParams(ImportResourceType type)
        {
            nlohmann::json j = nlohmann::json::object();
            for (const auto &spec : importParamSchema(type))
                j[spec.key] = spec.default_value;
            return j;
        }

        nlohmann::json sanitizeImportParams(ImportResourceType type,
                                            const nlohmann::json &params,
                                            const nlohmann::json &fallback)
        {
            nlohmann::json out = nlohmann::json::object();
            const auto &schema = importParamSchema(type);
            for (const auto &spec : schema)
            {
                nlohmann::json v = spec.default_value;
                if (fallback.is_object() && fallback.contains(spec.key))
                    v = fallback[spec.key];
                if (params.is_object() && params.contains(spec.key))
                    v = params[spec.key];

                switch (spec.kind)
                {
                case ImportParamKind::Bool:
                    if (v.is_boolean())
                        out[spec.key] = v.get<bool>();
                    else if (v.is_number_integer())
                        out[spec.key] = (v.get<int>() != 0);
                    else
                        out[spec.key] = spec.default_value.get<bool>();
                    break;

                case ImportParamKind::Int:
                case ImportParamKind::Enum:
                {
                    int iv = spec.default_value.get<int>();
                    if (v.is_number()) iv = (int)v.get<double>();
                    else if (v.is_string() && spec.kind == ImportParamKind::Enum)
                    {
                        const std::string sv = lowerAscii(v.get<std::string>());
                        for (size_t ei = 0; ei < spec.enum_options.size(); ++ei)
                        {
                            if (lowerAscii(spec.enum_options[ei]) == sv)
                            {
                                iv = (int)ei;
                                break;
                            }
                        }
                    }
                    iv = std::clamp(iv, (int)spec.min_value, (int)spec.max_value);
                    out[spec.key] = iv;
                    break;
                }

                case ImportParamKind::Float:
                {
                    double fv = spec.default_value.get<double>();
                    if (v.is_number()) fv = v.get<double>();
                    fv = std::clamp(fv, spec.min_value, spec.max_value);
                    out[spec.key] = fv;
                    break;
                }

                case ImportParamKind::String:
                    out[spec.key] = v.is_string() ? v.get<std::string>() : spec.default_value.get<std::string>();
                    break;
                }
            }

            // Preserve forward-compatible user aliases if supplied by tests/scripts:
            // e.g. `max_size` -> `size_limit`, `scale` -> `root_scale`
            if (params.is_object())
            {
                if (out.contains("size_limit") && !params.contains("size_limit") && params.contains("max_size") &&
                    params["max_size"].is_number())
                {
                    out["size_limit"] = std::clamp((int)params["max_size"].get<double>(), 0, 8192);
                }
                if (out.contains("root_scale") && !params.contains("root_scale") && params.contains("scale") &&
                    params["scale"].is_number())
                {
                    out["root_scale"] = std::clamp(params["scale"].get<double>(), 0.001, 1000.0);
                }
            }
            return out;
        }

        uint64_t fnv1a64(const void *data, size_t size, uint64_t seed)
        {
            const uint8_t *bytes = static_cast<const uint8_t *>(data);
            uint64_t h = seed;
            for (size_t i = 0; i < size; ++i)
            {
                h ^= (uint64_t)bytes[i];
                h *= 1099511628211ull;
            }
            return h;
        }

        uint64_t fnv1a64String(const std::string &s, uint64_t seed)
        {
            return fnv1a64(s.data(), s.size(), seed);
        }

        std::string hexUid64(uint64_t value)
        {
            char buf[20];
            std::snprintf(buf, sizeof(buf), "%016llx", (unsigned long long)value);
            return buf;
        }

    } // namespace Assets
} // namespace Genesis
