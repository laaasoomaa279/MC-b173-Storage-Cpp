# MC-b173-Storage-Cpp

We create an independent binary storage and compression layer, with no external library dependencies. Designed for **McRegion (`.mcr`)** + **NBT** + **DEFLATE / Zlib / Gzip**. By **C++20**. This layer is exposed via a pure C **ABI** (defined in the file `storage.h`)

This repository serves as the foundational persistence and binary serialization boundary for a modular reconstruction of **MC b173**

Its purpose is to encapsulate all RFC compression, Big-Endian NBT tree parsing, 4KiB sector allocation, and atomic disk I/O behind a simple and deterministic C interface, ensuring that each high-level engine module remains entirely independent of save file formats

## 1. To understand

This Module is an isolated and closed module, it doesn't contain **game logic**, **block registries**, **world generation**, or **third-party libraries**, that means no zlib, miniz, libdeflate, or external NBT parsers

### What is Inside (`src/`)
- **Checksums & Memory Spine (`checksum.cpp`):** IEEE 802.3 CRC-32, RFC 1950 Adler-32, thread-local error reporting (`st_last_error`), and unified heap memory ownership (`st_release_bytes`).
- **DEFLATE / Zlib / Gzip Decompression (`inflate.cpp`):** From-scratch RFC 1951 / 1950 / 1952 bitstream decoder supporting stored, fixed Huffman, and dynamic Huffman blocks with strict Adler-32, CRC-32, and ISIZE verification.
- **DEFLATE / Zlib / Gzip Compression (`deflate.cpp`):** From-scratch LZ77 sliding-window + Huffman encoder wrapped in standard Zlib (McRegion scheme 2) and Gzip streams.
- **Binary NBT Engine (`nbt.cpp`):** Strict Big-Endian reader, writer, deep-cloner, and tree builder covering Beta 1.7.3 tags (`TAG_End = 0` through `TAG_Compound = 10` only), Java Modified UTF-8 string conversion, and magic-byte auto-detection for Gzip, Zlib, or raw NBT files.
- **McRegion (`.mcr`) Sector Allocator (`region.cpp`):** 32x32 chunk region reader and writer managing the 8KiB header (locations + timestamps), 4096-byte sector alignment and file padding, free-sector reuse bitmap to prevent file bloat, and floor-divided negative chunk coordinate mapping.
- **Canonical b173 World & Chunk Serializers (`schema.cpp`):** Atomic `level.dat` persistence (`level.dat_new` -> `level.dat_old` -> `level.dat`) with full player state/inventory mapping, plus canonical chunk NBT conversion (`Blocks[32768]` in XZY order, 4-bit `Data`/`SkyLight`/`BlockLight` nibbles, `HeightMap[256]` in ZX order, and preserved `Entities`/`TileEntities`).

### What is Excluded
- ANYTHING RELATED TO REGISTRY/WORLDGEN/GAMEPLAY/.. AND DOESN'T HELP IN STORAGE-ONLY FEATURES

## 2. Verification & Screenshots

| Compression, Checksums & Live NBT Tree (`test_inspect.exe`) | Beta 1.7.3 Chunk Slice `Y=0..80` (`test_inspect.exe`) |
| :---: | :---: |
| ![Compression and NBT Inspector](Screenshots/pic1.png) | ![Chunk Cross-Section Slice](Screenshots/pic2.png) |

| 32x32 Region Sector Heatmap (`r.0.0.mcr`) | Atomic `level.dat` & `level.dat_old` Inspector |
| :---: | :---: |
| ![Region Sector Heatmap](Screenshots/pic3.png) | ![Atomic Level Inspector](Screenshots/pic4.png) |

**Live Round-Trip Verification Inside Real Minecraft Beta 1.7.3 (`Glacier_b173`):**

| Underwater Glowstone & Light Nibbles (`Y=59`) | Real Client World Selection (`level.dat`) |
| :---: | :---: |
| ![Submerged Glowstone Blocks](Screenshots/pic5.png) | ![Select World Menu](Screenshots/pic6.png) |

| Synthesized Chunk Terrain & Water Lake In-Game | Player Inventory, Armor & Stats (`level.dat`) |
| :---: | :---: |
| ![Synthesized Chunk In-Game](Screenshots/pic7.png) | ![Player Inventory In-Game](Screenshots/pic8.png) |

## 3. Module Structure

The codebase contains **8 focused, single-responsibility files** (1 public C header and 7 internal C++20 implementation files):

```text
MC-b173-Storage-Cpp/
├── include/
│   └── storage.h
├── src/
│   ├── internal.hpp
│   ├── checksum.cpp
│   ├── inflate.cpp
│   ├── deflate.cpp
│   ├── nbt.cpp
│   ├── region.cpp
│   └── schema.cpp
├── tests/
│   ├── test_c_abi.c
│   ├── test_compression_nbt.cpp
│   ├── test_region_world.cpp
│   └── test_inspect.cpp
├── CMakeLists.txt
└── README.md
```
## 3. Build & Run

Requires **CMake 3.21+**, **Ninja** (or MinGW Makefiles), and **MinGW-w64** (`g++` C++20 / `gcc` C11).

```powershell
# Configure and build in Release mode (-Wall -Wextra -Wpedantic -Werror)
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release

# Run all 4 automated CTest verification suites
ctest --test-dir build --output-on-failure -V

# Launch the interactive terminal dashboard
.\build\test_inspect.exe
```
