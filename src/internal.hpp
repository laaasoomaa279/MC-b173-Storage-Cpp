#ifndef STORAGE_INTERNAL_HPP
#define STORAGE_INTERNAL_HPP

#include "include\storage.h"

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

/*
We made this internal header to act as the shared C++20 spine connecting all translation units inside src/ behind the frozen C11 ABI in storage.h
Everything here stays strictly private to the library — opaque struct layouts (st_nbt, st_region), thread-local error reporting, unified malloc/free helpers paired with st_release_bytes(), strict Big-Endian & Little-Endian byte readers/writers, chunk XZY/ZX nibble indexing, and cross-file prototypes between checksum.cpp, inflate.cpp, deflate.cpp, nbt.cpp, region.cpp, and schema.cpp
No <windows.h>, no heavy static lookup tables, and no algorithm bodies belong in this file... those live strictly inside their dedicated .cpp units so every file stays clean, fast to compile, and well under 500 lines

We hope this spine keeps every module in src/ aligned and free of symbol or memory mismatches... Thank you
*/

struct st_nbt {
    st_nbt_type type           = ST_TAG_END;
    st_nbt_type list_elem_type = ST_TAG_END; // only used when type == ST_TAG_LIST

    union {
        int8_t  i8;
        int16_t i16;
        int32_t i32;
        int64_t i64;
        float   f32;
        double  f64;
    } num{};

    std::vector<int8_t>                        byte_array;
    std::string                                str;
    std::vector<st_nbt*>                       list_items;
    std::vector<std::pair<std::string, st_nbt*>> compound_entries; // preserves insertion order for deterministic round-trips

    st_nbt() = default;
    st_nbt(const st_nbt&)            = delete;
    st_nbt& operator=(const st_nbt&) = delete;

    ~st_nbt() {
        for (st_nbt* item : list_items) {
            delete item;
        }
        for (auto& entry : compound_entries) {
            delete entry.second;
        }
    }
};

struct st_region {
    std::FILE*           file = nullptr;
    uint32_t             locations[ST_REGION_CHUNK_COUNT]{};  // host-order packed: (sector_offset << 8) | sector_count
    uint32_t             timestamps[ST_REGION_CHUNK_COUNT]{}; // host-order epoch seconds
    std::vector<uint8_t> sector_used;                         // 1 = occupied, 0 = free (sectors 0 and 1 always reserved for header)

    st_region() = default;
    st_region(const st_region&)            = delete;
    st_region& operator=(const st_region&) = delete;

    ~st_region() {
        if (file != nullptr) {
            std::fclose(file);
            file = nullptr;
        }
    }
};

namespace st_internal {

enum : uint32_t {
    NBT_MAX_NESTING_DEPTH   = 512,              // guards against maliciously deep TAG_Compound/TAG_List stack overflow
    DEFLATE_MAX_OUTPUT_SIZE = 64u * 1024u * 1024u // 64 MiB safety cap against zip bombs during inflate
};

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 1, 2)))
#endif
void        set_error(const char* fmt, ...); // <- writes formatted message into thread-local buffer for st_last_error()
void        clear_error();                   // <- resets thread-local error string on success
const char* get_error();                     // <- returns thread-local error buffer (never NULL)

uint8_t* alloc_bytes(size_t size);                                           // <- unified std::malloc wrapper paired with st_release_bytes()
char*    alloc_cstr(const std::string& text);                                // <- duplicates string into st_release_bytes()-owned NUL-terminated buffer
uint8_t* vector_to_owned_bytes(const std::vector<uint8_t>& vec, size_t* out_size); // <- copies vector into st_release_bytes()-owned buffer

/* --- Strict Big-Endian Helpers (NBT, McRegion .mcr, Zlib) --- */

inline uint16_t read_be16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) |
                                  static_cast<uint16_t>(p[1]));
}

inline uint32_t read_be32(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8)  |
            static_cast<uint32_t>(p[3]);
}

inline uint64_t read_be64(const uint8_t* p) noexcept {
    return (static_cast<uint64_t>(read_be32(p)) << 32) |
            static_cast<uint64_t>(read_be32(p + 4));
}

inline float read_be_f32(const uint8_t* p) noexcept {
    return std::bit_cast<float>(read_be32(p));
}

inline double read_be_f64(const uint8_t* p) noexcept {
    return std::bit_cast<double>(read_be64(p));
}

inline void write_be16(uint8_t* p, uint16_t v) noexcept {
    p[0] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[1] = static_cast<uint8_t>(v & 0xFFu);
}

inline void write_be32(uint8_t* p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 8)  & 0xFFu);
    p[3] = static_cast<uint8_t>(v & 0xFFu);
}

inline void write_be64(uint8_t* p, uint64_t v) noexcept {
    write_be32(p, static_cast<uint32_t>(v >> 32));
    write_be32(p + 4, static_cast<uint32_t>(v & 0xFFFFFFFFu));
}

inline void append_be16(std::vector<uint8_t>& out, uint16_t v) {
    uint8_t buf[2];
    write_be16(buf, v);
    out.insert(out.end(), buf, buf + 2);
}

inline void append_be32(std::vector<uint8_t>& out, uint32_t v) {
    uint8_t buf[4];
    write_be32(buf, v);
    out.insert(out.end(), buf, buf + 4);
}

inline void append_be64(std::vector<uint8_t>& out, uint64_t v) {
    uint8_t buf[8];
    write_be64(buf, v);
    out.insert(out.end(), buf, buf + 8);
}

inline void append_be_f32(std::vector<uint8_t>& out, float v) {
    append_be32(out, std::bit_cast<uint32_t>(v));
}

inline void append_be_f64(std::vector<uint8_t>& out, double v) {
    append_be64(out, std::bit_cast<uint64_t>(v));
}

/* --- Strict Little-Endian Helpers (RFC 1951 DEFLATE, RFC 1952 Gzip) --- */

inline uint16_t read_le16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) |
                                (static_cast<uint16_t>(p[1]) << 8));
}

inline uint32_t read_le32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0])        |
          (static_cast<uint32_t>(p[1]) << 8)  |
          (static_cast<uint32_t>(p[2]) << 16) |
          (static_cast<uint32_t>(p[3]) << 24);
}

inline void write_le16(uint8_t* p, uint16_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

inline void write_le32(uint8_t* p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8)  & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

inline void append_le32(std::vector<uint8_t>& out, uint32_t v) {
    uint8_t buf[4];
    write_le32(buf, v);
    out.insert(out.end(), buf, buf + 4);
}

/* --- Beta 1.7.3 Chunk Indexing & 4-bit Nibble Helpers --- */

inline constexpr size_t chunk_block_index(int x, int y, int z) noexcept {
    return static_cast<size_t>((x * ST_CHUNK_DEPTH + z) * ST_CHUNK_HEIGHT + y); // XZY order
}

inline constexpr size_t chunk_height_index(int x, int z) noexcept {
    return static_cast<size_t>(z * ST_CHUNK_WIDTH + x); // ZX order
}

inline uint8_t nibble_get(const uint8_t* nibbles, size_t block_idx) noexcept {
    const uint8_t byte = nibbles[block_idx >> 1];
    return static_cast<uint8_t>((block_idx & 1u) ? ((byte >> 4) & 0x0Fu) : (byte & 0x0Fu));
}

inline void nibble_set(uint8_t* nibbles, size_t block_idx, uint8_t val) noexcept {
    uint8_t& byte = nibbles[block_idx >> 1];
    const uint8_t masked = static_cast<uint8_t>(val & 0x0Fu);
    if (block_idx & 1u) {
        byte = static_cast<uint8_t>((byte & 0x0Fu) | (masked << 4));
    } else {
        byte = static_cast<uint8_t>((byte & 0xF0u) | masked);
    }
}

/* --- Portable 64-bit File Seek / Tell (No <windows.h>) --- */

inline bool file_seek(std::FILE* f, int64_t offset, int origin) noexcept {
#if defined(_WIN32)
    return _fseeki64(f, offset, origin) == 0;
#else
    return fseeko(f, static_cast<off_t>(offset), origin) == 0;
#endif
}

inline int64_t file_tell(std::FILE* f) noexcept {
#if defined(_WIN32)
    return static_cast<int64_t>(_ftelli64(f));
#else
    return static_cast<int64_t>(ftello(f));
#endif
}

/* --- Cross-TU Internal Engine Prototypes --- */

bool deflate_raw_decompress(const uint8_t* src, size_t src_size, std::vector<uint8_t>& out, size_t* out_consumed); // <- implemented in inflate.cpp
bool deflate_raw_compress(const uint8_t* src, size_t src_size, int level, std::vector<uint8_t>& out);              // <- implemented in deflate.cpp

bool utf8_to_mutf8(const std::string& utf8, std::vector<uint8_t>& out);          // <- Java Modified UTF-8 encoder (nbt.cpp)
bool mutf8_to_utf8(const uint8_t* data, size_t len, std::string& out);           // <- Java Modified UTF-8 decoder (nbt.cpp)

} // namespace st_internal

#endif // STORAGE_INTERNAL_HPP