"""Optional decoders for a Player tied to a single, validated game package."""
import json
import struct
import zipfile


class ModulePlan:
    modules = ("builtin", "draco", "meshopt", "ktx2")

    def __init__(self, mode):
        self.mode = mode
        self.required = {}

    def observe(self, name, data):
        # Observe all entries, including secondary scenes and assets loaded by Lua.
        # A glTF buffer can sit in a separate .bin, with no image extension.
        if name.lower().endswith(".ktx2") or b"\xabKTX 20\xbb\r\n\x1a\n" in data:
            self.required.setdefault("ktx2", name)
        if not (name.lower().endswith((".glb", ".gltf")) or data.startswith(b"glTF")):
            return
        try:
            if data.startswith(b"glTF"):
                version, size, length, tag = struct.unpack_from("<III4s", data, 4)
                if version != 2 or size != len(data) or tag != b"JSON" or length > size - 20:
                    raise ValueError("unknown GLB layout")
                data = data[20:20 + length]
            # Parsing also handles escaped keys. Do not trust extensionsRequired alone.
            model = json.loads(data)
            if not isinstance(model, dict) or "asset" not in model:
                raise ValueError("unknown glTF layout")
            metadata = json.dumps(model, ensure_ascii=False)
        except (ValueError, RecursionError, struct.error):
            for codec in self.modules[1:]:
                self.required.setdefault(codec, name + " (unknown model layout)")
            return
        if "KHR_draco_mesh_compression" in metadata:
            self.required.setdefault("draco", name)
        if "_meshopt_compression" in metadata:
            self.required.setdefault("meshopt", name)
        # Embedded images may be in a base64 buffer or decoded buffer view.
        if any(key in metadata for key in ("KHR_texture_basisu", "image/ktx2", "data:", "_meshopt_compression")):
            self.required.setdefault("ktx2", name)

    def report(self):
        kept = [m for m in self.modules if self.mode == "full" or m in self.required]
        return dict(mode=self.mode, kept=kept, removed=[m for m in self.modules if m not in kept],
                    required_by=self.required)


def product_sizes(product):
    """Measure the final output, not the build tree containing unstripped objects."""
    if product.is_dir():
        files = {p.relative_to(product).as_posix(): p.stat().st_size for p in product.rglob("*") if p.is_file()}
        total = sum(files.values())
        prefix = ""
    else:
        total = product.stat().st_size
        with zipfile.ZipFile(product) as archive:
            files = {e.filename: e.file_size for e in archive.infolist()}
        prefix = "Payload/GenesisMobile.app/"
    if product.suffix == ".aar":
        native = sum(files["jni/arm64-v8a/" + lib] for lib in ("libgenesis_player.so", "libSDL2.so"))
        return dict(product=total, native=native, package=files.get("assets/genesis/boot.gpkg", 0),
                    font=files["assets/genesis/DejaVuSans.ttf"])
    if product.suffix in (".apk", ".aab"):
        prefix = "base/" if product.suffix == ".aab" else ""
        native = sum(files[prefix + "lib/arm64-v8a/" + lib] for lib in ("libmain.so", "libSDL2.so"))
        prefix += "assets/genesis/"
    else:
        native = files[prefix + "GenesisMobile"]
    return dict(product=total, native=native, package=files[prefix + "boot.gpkg"],
                font=files[prefix + "DejaVuSans.ttf"])
