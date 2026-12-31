/*
 * Genesis Render - Asset Pipeline types, resource classifications & parameter schemas
 *
 * Inspired by Godot 4 master's ResourceImporter / EditorFileSystem architecture:
 *  1. Two major asset classes:
 *       - AnyFile          : arbitrary / unknown / passthrough / raw / text files
 *       - EngineImportable : textures (2D/2DArray/3D/Cubemap/Atlas/Image/BitMap),
 *                            3D scenes/models, audio streams, video streams,
 *                            SDF fonts, JSON scenes/materials/bus-layouts,
 *                            scripts, shaders, Gaussian splats, and packages.
 *  2. Structured per-type parameter schemas driving JSON `.import` sidecars,
 *     project-wide default presets, C++/Lua/JS APIs, and the ImGui Import dock.
 */
#ifndef __GENESIS_ASSET_TYPES_HPP__
#define __GENESIS_ASSET_TYPES_HPP__

#include "external/json.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace Genesis
{
    namespace Assets
    {
        //======================================================================
        // Major Class (Requirement 2: Two major asset categories)
        //======================================================================
        enum class AssetMajorClass : uint32_t
        {
            AnyFile = 0,          // Arbitrary / unknown / passthrough / raw / plain files
            EngineImportable = 1, // Dedicated engine-importable resource types
        };

        const char *assetMajorClassName(AssetMajorClass cls);

        //======================================================================
        // Concrete "Import As" Resource Type
        //======================================================================
        enum class ImportResourceType : uint32_t
        {
            // Class 1: Any file / Passthrough / Generic containers
            Keep = 0,       // Keep file as-is (passthrough bytes, zero alteration)
            RawBytes,       // Imported binary blob (.graw) with integrity metadata
            TextFile,       // Imported text (.gtxt) with BOM / line-ending normalization

            // Class 2A: Image / Texture family
            Texture2D,      // Standard 2D GPU/PBR texture (sRGB/Linear, Mips, Filter, Wrap, Resize)
            Texture2DArray, // Sliced multi-layer 2D texture array (.gtex + native GPU Tex2DArray)
            Texture3D,      // Sliced volumetric 3D texture (.gtex + native GPU Tex3D)
            Cubemap,        // 6-face environment cubemap (.gtex + native GPU TexCube)
            AtlasTexture,   // Sub-region / trimmed sprite atlas texture (.gtex)
            Image,          // Uncompressed CPU-accessible ImageData resource (.gtex)
            BitMap,         // 1-bit alpha/luminance mask resource (.gtex + BitMapData)

            // Class 2B: 3D Scenes & Geometry
            Scene3D,        // Full 3D scene/character hierarchy (glTF/GLB/FBX/OBJ)
            MeshLibrary,    // Static geometry-only mesh collection (strips skins/clips)

            // Class 2C: Audio & Video Multimedia
            AudioStream,    // WAV/MP3 decoded, trimmed, resampled, gained PCM stream (.gaud.wav)
            VideoStream,    // MP4/MOV/MKV/WebM/AVI/H264 probed stream + poster frame (.gvid.json)

            // Class 2D: Fonts
            FontSDF,        // TrueType/OpenType SDF font atlas configuration (.gfnt.json)

            // Class 2E: Engine Declarative & Code Assets
            JsonScene,      // Declarative ECS .scene.json with dependency tracking
            MaterialAsset,  // Declarative .material.json / .mat.json
            AudioBusLayout, // AudioServer bus DAG layout JSON
            ScriptAsset,    // Lua / JavaScript source with BOM & LF sanitization
            ShaderSource,   // GLSL / WGSL / MSL shader source
            GaussianSplat,  // 3D Gaussian Splatting point cloud (.ply / .splat / .spz)
            AssetPackage,   // Packed .gpkg archive
            SpriteSequence,  // Numbered frame sequence / sprite manifest -> atlas + .gseq.json

            Ktx2, // GPU texture container, preserves the supplied mip chain
            Count
        };

        const char *importResourceTypeId(ImportResourceType type);
        const char *importResourceTypeDisplayName(ImportResourceType type);
        bool parseImportResourceType(const std::string &id_or_name, ImportResourceType &out);

        AssetMajorClass majorClassForType(ImportResourceType type);
        bool isImageImportType(ImportResourceType type);
        bool isModelImportType(ImportResourceType type);

        // Determines the natural default ImportResourceType for a file path/extension,
        // and lists all valid "Import As" target types selectable in the Import dock.
        ImportResourceType defaultImportTypeForPath(const std::string &path);
        std::vector<ImportResourceType> compatibleImportTypesForPath(const std::string &path);

        //======================================================================
        // Import Parameter Schema (drives UI Inspector + validation + defaults)
        //======================================================================
        enum class ImportParamKind : uint32_t
        {
            Bool = 0,
            Int,
            Float,
            Enum,
            String,
        };

        struct ImportParamSpec
        {
            std::string key;
            std::string label;
            std::string group;
            ImportParamKind kind = ImportParamKind::Bool;
            nlohmann::json default_value;
            double min_value = 0.0;
            double max_value = 1.0;
            std::vector<std::string> enum_options;
            std::string tooltip;
        };

        const std::vector<ImportParamSpec> &importParamSchema(ImportResourceType type);
        nlohmann::json builtInDefaultParams(ImportResourceType type);
        // Normalizes & clamps `params` against `type`'s schema, filling missing keys from `fallback`.
        nlohmann::json sanitizeImportParams(ImportResourceType type,
                                            const nlohmann::json &params,
                                            const nlohmann::json &fallback);

        //======================================================================
        // Import Status & Asset Record
        //======================================================================
        enum class ImportState : uint32_t
        {
            Unimported = 0, // Indexed source file using transparent defaults (no artifact yet)
            UpToDate,       // Generated artifact matches source + params hash
            Dirty,          // Source or .import changed; queued for reimport
            Failed,         // Last import attempt reported an error
            Passthrough,    // Keep / AnyFile passthrough ready
        };

        const char *importStateName(ImportState state);

        struct BitMapData
        {
            uint32_t width = 0;
            uint32_t height = 0;
            std::vector<uint8_t> bits; // Row-major packed bits: bit (y * width + x)

            bool valid() const { return width > 0 && height > 0 && bits.size() >= ((size_t)width * height + 7) / 8; }
            bool getBit(uint32_t x, uint32_t y) const
            {
                if (x >= width || y >= height) return false;
                const size_t idx = (size_t)y * width + x;
                const size_t byte_i = idx >> 3;
                if (byte_i >= bits.size()) return false;
                return ((bits[byte_i] >> (idx & 7)) & 1u) != 0;
            }
            void setBit(uint32_t x, uint32_t y, bool value)
            {
                if (x >= width || y >= height) return;
                const size_t idx = (size_t)y * width + x;
                const size_t byte_i = idx >> 3;
                if (byte_i >= bits.size()) return;
                if (value)
                    bits[byte_i] |= (uint8_t)(1u << (idx & 7));
                else
                    bits[byte_i] &= (uint8_t)~(1u << (idx & 7));
            }
            size_t trueBitCount() const;
        };

        struct AssetRecord
        {
            std::string uid;                   // Deterministic FNV-1a 64-bit hex ID from virtual path
            std::string virtual_path;          // e.g. "res://textures/import_slices.png"
            std::string relative_path;         // e.g. "textures/import_slices.png"
            std::string source_path;           // Resolved filesystem path
            std::string canonical_path;        // Symlink-resolved physical path identity
            std::string sidecar_path;          // "<source_path>.import"
            std::string artifact_path;         // "<root>/.genesis/imported/<uid>.<ext>"
            std::string secondary_artifact;    // Optional secondary output (e.g. video poster .gtex)

            AssetMajorClass major_class = AssetMajorClass::AnyFile;
            ImportResourceType import_type = ImportResourceType::Keep;
            ImportState state = ImportState::Unimported;

            nlohmann::json params = nlohmann::json::object();
            bool has_custom_sidecar = false;   // True when a `<file>.import` exists on disk

            uint64_t source_size = 0;
            int64_t source_mtime_ns = 0;
            int64_t sidecar_mtime_ns = 0;
            uint64_t content_hash = 0;
            uint64_t import_generation = 0;

            // Sub-files referenced by this asset (e.g. .gltf -> .bin / textures, .scene.json -> assets).
            // Stored as canonical path identities so edits to sub-files cascade-reimport this parent.
            std::vector<std::string> dependencies;

            // Summary metadata populated during import / inspection (dimensions, duration, meshes, etc.)
            nlohmann::json metadata = nlohmann::json::object();
            std::string last_error;
        };

        struct GeneratedFileEntry
        {
            std::string artifact_path;
            std::string file_name;
            std::string source_virtual_path;
            ImportResourceType import_type = ImportResourceType::Keep;
            uint64_t size_bytes = 0;
            bool orphan = false;
        };

        struct SceneAssetRef
        {
            std::string raw_reference;
            std::string resolved_path;
            std::string virtual_path;
            std::string role; // e.g. "Texture", "Model", "Audio", "Font", "Video", "Script", "Scene", "Package"
            ImportResourceType import_type = ImportResourceType::Keep;
            AssetMajorClass major_class = AssetMajorClass::AnyFile;
            bool exists = false;
            bool tracked_in_pipeline = false;
            bool import_verified = false;
        };

        struct SceneCoverageReport
        {
            std::string scene_id;
            std::string scene_label;
            size_t total_assets = 0;
            size_t existing_assets = 0;
            size_t imported_ok = 0;
            size_t engine_importable_count = 0;
            size_t any_file_count = 0;
            bool all_passed = false;
            std::vector<SceneAssetRef> assets;
            std::vector<std::string> issues;
        };

        // Stable 64-bit FNV-1a hash helpers
        uint64_t fnv1a64(const void *data, size_t size, uint64_t seed = 14695981039346656037ull);
        uint64_t fnv1a64String(const std::string &s, uint64_t seed = 14695981039346656037ull);
        std::string hexUid64(uint64_t value);

    } // namespace Assets
} // namespace Genesis

#endif /* __GENESIS_ASSET_TYPES_HPP__ */
