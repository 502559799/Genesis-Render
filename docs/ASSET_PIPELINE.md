# Genesis Asset Pipeline & Runtime Import System (v8)

Inspired by **Godot Engine (`master` branch: `core/io/resource_importer.h`, `editor/editor_file_system.h`, `editor/import_dock.h`)**, Genesis v8 introduces a full runtime & editor **Asset Pipeline** (`src/genesis/assets/`) paired with an interactive **FileSystem & Import Studio** (`demo/filesystem_import_studio.{hpp,cpp}`).

![Asset Pipeline & Import Studio (Metal)](images/features/mtl_asset_pipeline_studio.png)

---

## 1. Design Goals & Architectural Highlights

1. **Two Top-Level Asset Classes (`AssetMajorClass`)**:
   - **Class 1 — `AnyFile` (Arbitrary / Unknown / Passthrough Files)**: Indexes *every* file in `res://` regardless of extension (e.g. `.tflite`, `.bin`, `.md`, `.csv`, `.txt`, `.unknown_xyz`), supporting `Keep` (zero-copy passthrough), `RawBytes` (`.graw` binary blob with FNV-1a integrity metadata), and `TextFile` (`.gtxt` UTF-8 BOM stripping & LF line-ending normalization).
   - **Class 2 — `EngineImportable` (Engine-Recognized Resource Types)**: Covers images/textures, 3D scenes/models, audio streams, video streams, TrueType SDF fonts, declarative JSON scenes/materials/audio-bus layouts, Lua/JS scripts, shaders, 3D Gaussian splats, and `.gpkg` packages.
2. **Clean Source Tree by Default**:
   - Indexing `assets/` does **not** pollute the repository with hundreds of unsolicited `.import` files. Uncustomized assets use deterministic per-type defaults transparently; `<file>.import` JSON sidecars and `<root>/.genesis/imported/` binary artifacts are written only when parameters/types are customized or explicitly imported.
3. **Symlink-Safe Physical File Identity (`macOS /tmp <-> /private/tmp`)**:
   - `ResourceIO::canonicalPathIdentity` and `stat` `(st_dev, st_ino)` `samePhysicalFile` unify virtual `res://...` paths, relative paths, and symlinked filesystem paths across `AssetPipeline`, `TextureCache`, `RenderScene`, `AnimationSystem`, and `AudioServer`.
4. **Non-Destructive Folder Ignore (`.gdignore` / `.genesisignore`)**:
   - Ignoring a folder hides its contents from the active `res://` index while **strictly preserving** any existing `<file>.import` sidecars on disk. Unignoring the folder immediately restores all custom user import parameters.
5. **Sub-File Dependency Graph & Cascade Auto-Reimport**:
   - Importers extract external sub-file dependencies (e.g. split `.gltf` -> `.bin` + textures, `.obj` -> `.mtl`, `.scene.json` -> referenced models/materials/textures). `pollChanges()` tracks both nanosecond `mtime` and fast 64-bit content hashes so even same-millisecond, equal-size binary edits to a `.bin` buffer automatically invalidate and reimport its parent `.gltf`.
6. **Zero-Distortion Skeletal `root_scale`**:
   - Scaling hierarchical/skinned glTF/FBX models (`genesis_humanoid.glb`) injects a synthetic `__import_root__` wrapper node (`Mat4::scale(root_scale)`) while shifting node indices, skin joint indices, `skeleton_root`, and animation track targets in lockstep without mutating `inverse_bind_matrices` — eliminating bind-pose collapse and $s^2$ double-scaling under animation.
7. **Four-Backend Native Multi-Layer GPU Textures**:
   - OpenGL (`GL_TEXTURE_2D_ARRAY` / `GL_TEXTURE_3D`), Vulkan (`VK_IMAGE_VIEW_TYPE_2D_ARRAY` / `VK_IMAGE_TYPE_3D`), Metal (`MTLTextureType2DArray` / `MTLTextureType3D`), and WebGPU (`WGPUTextureDimension_2D` array / `3D`) natively upload and per-slice read back `Texture2DArray` and `Texture3D` `.gtex` containers, and honor live `RGBA8_SRGB` vs `RGBA8_UNORM` format switches.

---

## 2. Supported `ImportResourceType` Matrix (19 Types)

| Major Class | `Import As` Type | Source Extensions | Generated Artifact | Key Configurable Parameters |
|---|---|---|---|---|
| `AnyFile` | `Keep` | `*` (any file) | *(passthrough)* | Zero-modification byte passthrough |
| `AnyFile` | `RawBytes` | `*` (any file) | `<uid>.graw` | `compute_checksum`, byte-length verification |
| `AnyFile` | `TextFile` | `.txt`, `.md`, `.csv`, `.json`, `*` | `<uid>.gtxt` | `strip_utf8_bom`, `normalize_lf`, `trim_trailing_space` |
| `EngineImportable` | `Texture2D` | `.png`, `.jpg`, `.tga`, `.bmp`, `.hdr` | `<uid>.gtex` | `color_space`, `srgb`, `mipmaps`, `filter`, `wrap`, `flip_y`, `size_limit`, `invert_color`, `premultiply_alpha` |
| `EngineImportable` | `Texture2DArray` | `.png`, `.jpg`, `.tga`, `.bmp`, `.hdr` | `<uid>.gtex` (`layers=H*V`) | `h_slices`, `v_slices`, `srgb`, `filter`, `wrap`, `slice_size_limit`, `preview_layer` |
| `EngineImportable` | `Texture3D` | `.png`, `.jpg`, `.tga`, `.bmp`, `.hdr` | `<uid>.gtex` (`depth=H*V`) | `h_slices`, `v_slices`, `srgb`, `filter`, `wrap`, `slice_size_limit`, `preview_slice` |
| `EngineImportable` | `Cubemap` | `.hdr`, `.png`, `.jpg`, `.tga` | `<uid>.gtex` (`6 faces`) | `layout` (Auto/Cross/Strip/Equirect), `face_size`, `srgb`, `filter` |
| `EngineImportable` | `AtlasTexture` | `.png`, `.jpg`, `.tga`, `.bmp` | `<uid>.gtex` | `region_x`, `region_y`, `region_w`, `region_h`, `trim_alpha`, `margin`, `srgb`, `filter` |
| `EngineImportable` | `Image` | `.png`, `.jpg`, `.tga`, `.bmp`, `.hdr` | `<uid>.gtex` | `size_limit`, `force_grayscale`, `flip_x`, `flip_y`, `invert_color` |
| `EngineImportable` | `BitMap` | `.png`, `.jpg`, `.tga`, `.bmp` | `<uid>.gtex` (1-bit mask) | `threshold`, `channel_source` (Alpha/Luma/Red), `invert_bits`, `size_limit` |
| `EngineImportable` | `Scene3D` | `.glb`, `.gltf`, `.fbx`, `.obj` | `<uid>.gmdl.json` | `root_scale`, `import_animations`, `animation_fps`, `import_skins`, `import_materials`, `generate_normals`, `generate_tangents`, `flip_uvs` |
| `EngineImportable` | `MeshLibrary` | `.glb`, `.gltf`, `.fbx`, `.obj` | `<uid>.gmdl.json` | Static mesh extraction (strips skins & clips), `root_scale`, `merge_by_material`, `recenter_pivot` |
| `EngineImportable` | `AudioStream` | `.wav`, `.mp3` | `<uid>.gaud.wav` | `loop_mode` (Disabled/Forward/PingPong), `force_mono`, `sample_rate`, `normalize`, `gain_db`, `trim_silence`, `trim_begin_sec`, `trim_end_sec` |
| `EngineImportable` | `VideoStream` | `.mp4`, `.mov`, `.mkv`, `.webm`, `.avi` | `<uid>.gvid.json` + poster | `extract_poster`, `poster_time_sec`, `poster_max_size`, `loop`, `audio_track`, `decode_threads` |
| `EngineImportable` | `FontSDF` | `.ttf`, `.otf` | `<uid>.gfnt.json` | `atlas_size`, `glyph_pixel_height`, `sdf_spread`, `preload_ascii` |
| `EngineImportable` | `JsonScene` | `.scene.json` | `<uid>.gscn.json` | `validate_references`, `minify` |
| `EngineImportable` | `MaterialAsset` | `.material.json` | `<uid>.gmat.json` | `validate_textures` |
| `EngineImportable` | `AudioBusLayout` | `*bus_layout*.json` | `<uid>.gbus.json` | `validate_sends` |
| `EngineImportable` | `ScriptAsset` | `.lua`, `.js` | `<uid>.gscr` | `strip_utf8_bom`, `normalize_lf` (active even before `.import` creation) |
| `EngineImportable` | `ShaderSource` | `.glsl`, `.vert`, `.frag`, `.comp`, `.wgsl`, `.msl` | `<uid>.gshd` | `normalize_lf` |
| `EngineImportable` | `GaussianSplat` | `.ply`, `.splat` | `<uid>.gspl.json` | `max_splats`, `opacity_Floor` |
| `EngineImportable` | `AssetPackage` | `.gpkg` | `<uid>.gpkg.json` | `verify_crc` |

---

## 3. Editor Workflow & CLI Verification

### Interactive Verification on macOS
```bash
# Launch directly into the Asset Pipeline & Import Studio 3D verification stage (Metal / GL / Vulkan / WebGPU)
./build/bin/genesis_demo --backend metal --scene asset_pipeline --width 1440 --height 900

# Or open the FileSystem & Import dock on top of ANY of the 22 existing scenes:
./build/bin/genesis_demo --backend metal --scene showcase --lab filesystem

# Or mount a custom asset directory right from startup:
./build/bin/genesis_demo --backend metal --asset-dir /path/to/your_assets --scene asset_pipeline
```

Inside the **FileSystem & Asset Import Pipeline** window (accessible anytime via top menu bar `FileSystem & Import` or `Windows -> FileSystem & Import Studio`):
- **Switching Paths & Selecting External Resources**:
  1. **Editable `Path:` Bar + `Go`**: Paste or type any directory path (supports `~`) and press `Enter`/`Go` to hot-remount `res://` (`AssetPipeline::mountRoot`), or paste a file path to immediately index and select that single resource.
  2. **`Browse Root Folder...`**: Opens the built-in cross-platform disk browser with quick-jump bookmarks (`Default assets/`, `Workspace`, `Home (~)`, `Desktop`, `Downloads`, `/tmp`, `.. Up`) to mount any folder as the active `res://` root while keeping engine live-reload hooks intact (`Reset Default Root` restores `assets/` in one click).
  3. **`Select External File...`**: Browse any folder outside `res://` and pick an individual file either **in-place (`ext://...`)** or **copied into the current `res://` subfolder** (`AssetPipeline::registerExternalFile`), immediately highlighting it in the `ext:// (External)` bucket and opening its `Import Dock` & `Preview`.
  4. **OS Drag & Drop**: Drag a folder from macOS Finder into the window to switch `res://` to that folder, or drag any file to mount and select it immediately.
- **Folder Tree**: Click `Ignore` / `Unignore` to toggle `.gdignore` on any directory and observe live asset filtering without losing sidecar settings.
- **Asset Browser**: Filter by `All Classes` / `1. AnyFile` / `2. EngineImportable` or search substring; `Cmd/Ctrl+Click` or `Shift+Click` multiple assets and click `Reimport Selected`.
- **Import Dock**: Switch `Import As` (e.g. `import_slices.png` between `Texture2D`, `Texture2DArray`, `Texture3D`, `Cubemap`, `AtlasTexture`, `Image`, `BitMap`), tweak parameters (`Force sRGB`, `Invert RGB`, `Size Limit`, `Root Scale` on `genesis_humanoid.glb`, `Trim End (sec)` on `audio/*.mp3`), click **Reimport**, and watch the 3D stage update live! Use **Save as Default** / **Reset Default** to manage project-wide presets.
- **Preview & Live Verify**: Inspect individual slices of `Texture2DArray`/`Texture3D`, click **Verify Native RHI GPU Upload & Slice Readback** to run live hardware texture upload & slice readback on the active backend, audition imported audio via `AudioServer`, spawn 3D models, or hot-swap the engine SDF font.
- **Generated (`.genesis`)**: Inspect `.genesis/imported/` artifacts, clean orphan files, or purge all generated caches.
- **Scene Coverage (22)**: Run one-click per-scene or full 22-scene asset resolution & import verification, and switch scenes directly.

### Automated Unit & Cross-Backend GPU Tests
```bash
# Run dedicated Asset Pipeline CPU + 4-backend (OpenGL, Vulkan, Metal, WebGPU) GPU tests:
./build/bin/genesis_tests --filter asset_pipeline

# Run the complete 355-test engine suite + cross-backend pixel parity checks:
./build/bin/genesis_tests
```
