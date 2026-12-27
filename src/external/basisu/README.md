# Basis Universal runtime subset

The transcoder and Zstandard decompressor come from [Basis Universal v1_60](https://github.com/BinomialLLC/basis_universal/tree/v1_60). The engine compiles the KTX2 reader with ASTC, ETC and RGBA output. Unused format tables and the offline encoder are omitted. The only source adaptation is an explicit `<exception>` include in `basisu_containers_impl.h` for Emscripten libc++.

See [Apache-2.0](LICENSE) for Basis Universal and [BSD](zstd/LICENSE) for the bundled Zstandard files. Ship applicable notices with redistributions.
