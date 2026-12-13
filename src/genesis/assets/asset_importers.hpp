/*
 * Genesis Render - Asset Pipeline importers & dependency scanner
 */
#ifndef __GENESIS_ASSET_IMPORTERS_HPP__
#define __GENESIS_ASSET_IMPORTERS_HPP__

#include "assets/asset_formats.hpp"
#include "assets/asset_types.hpp"
#include "resource/resource_types.hpp"

#include <memory>
#include <string>
#include <vector>

namespace Genesis
{
    namespace Assets
    {
        struct ImportExecutionResult
        {
            bool ok = false;
            std::string artifact_path;
            std::string secondary_artifact;
            nlohmann::json metadata = nlohmann::json::object();
            std::vector<std::string> dependencies;
            std::string error;

            // Optional in-memory products ready for immediate runtime caching
            std::shared_ptr<GtexContainer> gtex;
            std::shared_ptr<ModelData> model;
        };

        // Scans external sub-file references (e.g. .gltf -> .bin / external images,
        // .obj -> .mtl / maps, .scene.json / .material.json -> referenced assets).
        // Returned paths are canonicalized via ResourceIO::canonicalPathIdentity.
        std::vector<std::string> scanAssetDependencies(const std::string &source_path,
                                                       const std::string &asset_root);

        // Applies text sanitization rules (UTF-8 BOM removal, CRLF->LF, trailing trim).
        std::string transformImportedText(const std::string &raw_text, const nlohmann::json &params);

        // Applies non-destructive 3D model import transforms (synthetic root_scale
        // preserving skeletal bind poses, animation/skin/material toggles, UV flip,
        // normal/tangent regeneration, or MeshLibrary flattening).
        std::shared_ptr<ModelData> buildImportedModel(const std::string &source_path,
                                                      ImportResourceType type,
                                                      const nlohmann::json &params,
                                                      std::string *error = nullptr);

        // Builds an in-memory GtexContainer for any image-based ImportResourceType.
        bool buildImportedGtex(const std::string &source_path,
                               ImportResourceType type,
                               const nlohmann::json &params,
                               GtexContainer &out_gtex,
                               nlohmann::json &out_metadata,
                               std::string *error = nullptr);

        // Portable playback fields only. Source files and import settings stay in the editor cache.
        nlohmann::json spriteSequenceDescriptor(const nlohmann::json &metadata,
                                                const std::string &atlas_filename);

        // Executes a full import of `record` and writes generated artifacts into `imported_dir`.
        ImportExecutionResult executeAssetImport(const AssetRecord &record,
                                                 const std::string &asset_root,
                                                 const std::string &imported_dir);

    } // namespace Assets
} // namespace Genesis

#endif /* __GENESIS_ASSET_IMPORTERS_HPP__ */
