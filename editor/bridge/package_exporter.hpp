/*
 * Genesis Render Editor - GENPKG01 Runtime Asset Package (.gpkg) Exporter & Importer
 *
 * Packages any authored 3D, 2D or mixed 2D+3D scene into a self-contained
 * `GENPKG01` binary archive loadable directly by `GenesisDemo`'s Asset Package
 * Browser (as well as re-importable into Genesis Editor for roundtrip editing).
 */
#ifndef __GENESIS_EDITOR_BRIDGE_PACKAGE_EXPORTER_HPP__
#define __GENESIS_EDITOR_BRIDGE_PACKAGE_EXPORTER_HPP__

#include "editor/bridge/scene_io_bridge.hpp"
#include "engine/engine.hpp"

#include <cstddef>
#include <cstdint>
#include <string>

namespace Genesis
{
    namespace Editor
    {
        struct PackageExportOptions
        {
            std::string package_path;           // Target `.gpkg` path
            std::string package_name;           // Optional display/manifest name
            std::string asset_root;             // Project `res://` physical root
            std::string staging_dir;            // Optional persistent editable source folder
            bool keep_staging_dir = false;
            EditorCameraPersistState view_state;
            std::string source_scene;           // Only the project entry scene inherits game settings
            bool emit_closure_manifest = true;  // Writes config/dependency_closure.json into the .gpkg
            uint64_t max_package_bytes = 0;     // 0 = unlimited; >0 enforces hard archive byte budget
        };

        struct PackageExportResult
        {
            bool ok = false;
            std::string package_path;
            std::string staging_dir;
            size_t file_count = 0;
            uint64_t package_bytes = 0;
            size_t entity_count = 0;
            size_t material_count = 0;
            size_t closure_node_count = 0;
            size_t closure_missing_count = 0;
            size_t closure_cycle_count = 0;
            uint64_t estimated_cpu_bytes = 0;
            uint64_t estimated_gpu_bytes = 0;
            std::string error;
        };

        class PackageExporter
        {
        public:
            // Exports the live scene + all referenced textures/HDR/models/scripts/audio
            // into a verified `GENPKG01` `.gpkg` archive.
            static PackageExportResult exportSceneToGpkg(Engine &engine, const PackageExportOptions &opts);

            // Writes a `GENPKG01` archive from an existing staging directory containing `package.json`.
            static bool buildGpkgFromDirectory(const std::string &source_dir,
                                               const std::string &output_gpkg_path,
                                               size_t *out_file_count = nullptr,
                                               uint64_t *out_bytes = nullptr,
                                               std::string *error = nullptr);

            // Extracts and loads a `.gpkg` archive directly into the Editor for preview & editing.
            static bool importGpkgIntoEditor(Engine &engine,
                                             const std::string &gpkg_path,
                                             UidGenerator &uids,
                                             std::string *out_scene_name = nullptr,
                                             EditorCameraPersistState *out_view_state = nullptr,
                                             std::string *error = nullptr);
        };

    } // namespace Editor
} // namespace Genesis

#endif /* __GENESIS_EDITOR_BRIDGE_PACKAGE_EXPORTER_HPP__ */
