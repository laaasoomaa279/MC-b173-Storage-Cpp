#include "storage.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

struct BytesDeleter {
    void operator()(void* p) const noexcept { st_release_bytes(p); }
};
struct NbtDeleter {
    void operator()(st_nbt* t) const noexcept { st_nbt_destroy(t); }
};

using BytesPtr = std::unique_ptr<uint8_t, BytesDeleter>;
using CStrPtr  = std::unique_ptr<char, BytesDeleter>;
using NbtPtr   = std::unique_ptr<st_nbt, NbtDeleter>;

int g_failures = 0;

void check_fail(const char* expr, int line, const char* msg = nullptr) {
    ++g_failures;
    std::fprintf(stderr, "FAIL [line %d]: %s", line, expr);
    if (msg) std::fprintf(stderr, " (%s)", msg);
    const char* err = st_last_error();
    if (err && err[0]) std::fprintf(stderr, " | last_error=\"%s\"", err);
    std::fprintf(stderr, "\n");
}

#define CHECK(cond) do { if (!(cond)) check_fail(#cond, __LINE__); } while (0)
#define CHECK_MSG(cond, msg) do { if (!(cond)) check_fail(#cond, __LINE__, (msg)); } while (0)

fs::path get_test_tmp_dir() {
    fs::path dir = fs::exists("CMakeCache.txt") ? fs::path("test_tmp") : fs::path("build") / "test_tmp";
    fs::create_directories(dir);
    return dir;
}

uint32_t xorshift32(uint32_t& state) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

std::vector<uint8_t> make_terrain_like_32k() {
    std::vector<uint8_t> buf(32768, 0);
    for (size_t x = 0; x < 16; ++x) {
        for (size_t z = 0; z < 16; ++z) {
            const size_t base = (x * 16 + z) * 128;
            const size_t surface = 60 + ((x + z) & 7u);
            buf[base] = 7; // bedrock
            for (size_t y = 1; y < surface - 3; ++y) buf[base + y] = 1; // stone
            for (size_t y = surface - 3; y < surface; ++y) buf[base + y] = 3; // dirt
            buf[base + surface] = 2; // grass
        }
    }
    return buf;
}

std::vector<uint8_t> make_prng_64k() {
    std::vector<uint8_t> buf(65536);
    uint32_t rng = 0x9E3779B9u;
    for (size_t i = 0; i < buf.size(); ++i) {
        buf[i] = static_cast<uint8_t>(xorshift32(rng) & 0xFFu);
    }
    return buf;
}

bool contains_bytes(const uint8_t* hay, size_t hay_len, const uint8_t* needle, size_t needle_len) {
    if (needle_len == 0 || hay_len < needle_len) return false;
    for (size_t i = 0; i <= hay_len - needle_len; ++i) {
        if (std::memcmp(hay + i, needle, needle_len) == 0) return true;
    }
    return false;
}

void test_checksums() {
    const uint8_t crc_in[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    CHECK(st_crc32(0u, crc_in, sizeof(crc_in)) == 0xCBF43926u);
    uint32_t crc_inc = st_crc32(0u, crc_in, 4);
    crc_inc = st_crc32(crc_inc, crc_in + 4, 5);
    CHECK(crc_inc == 0xCBF43926u);
    CHECK(st_crc32(0u, nullptr, 0) == 0u);

    const uint8_t adl_in[] = {'W', 'i', 'k', 'i', 'p', 'e', 'd', 'i', 'a'};
    CHECK(st_adler32(1u, adl_in, sizeof(adl_in)) == 0x11E60398u);
    uint32_t adl_inc = st_adler32(1u, adl_in, 4);
    adl_inc = st_adler32(adl_inc, adl_in + 4, 5);
    CHECK(adl_inc == 0x11E60398u);
    CHECK(st_adler32(1u, nullptr, 0) == 1u);
}

void verify_roundtrip(const uint8_t* data, size_t size, int level, bool gzip) {
    size_t comp_sz = 0, dec_sz = 0;
    BytesPtr comp{gzip ? st_deflate_gzip(data, size, level, &comp_sz)
                       : st_deflate_zlib(data, size, level, &comp_sz)};
    CHECK(comp != nullptr);
    CHECK(comp_sz > 0);
    if (!comp) return;

    BytesPtr dec{gzip ? st_inflate_gzip(comp.get(), comp_sz, &dec_sz)
                      : st_inflate_zlib(comp.get(), comp_sz, &dec_sz)};
    CHECK(dec != nullptr);
    CHECK(dec_sz == size);
    if (dec && size > 0) {
        CHECK(std::memcmp(dec.get(), data, size) == 0);
    }
}

void test_compression_roundtrips_and_errors() {
    // 0-byte empty buffer
    verify_roundtrip(nullptr, 0, 6, false);
    verify_roundtrip(nullptr, 0, 6, true);

    // Small string & RLE overlapping back-reference ("ABCABC...")
    const char* small_str = "Beta 1.7.3 storage!";
    verify_roundtrip(reinterpret_cast<const uint8_t*>(small_str), std::strlen(small_str), 6, false);
    verify_roundtrip(reinterpret_cast<const uint8_t*>(small_str), std::strlen(small_str), 6, true);

    std::vector<uint8_t> rle(1500);
    for (size_t i = 0; i < rle.size(); ++i) rle[i] = static_cast<uint8_t>('A' + (i % 3));
    verify_roundtrip(rle.data(), rle.size(), 6, false);
    verify_roundtrip(rle.data(), rle.size(), 6, true);

    // 32 KiB repetitive terrain across levels 0, 1, 6, 9
    const auto terrain = make_terrain_like_32k();
    const int levels[] = {0, 1, 6, 9};
    for (int lvl : levels) {
        verify_roundtrip(terrain.data(), terrain.size(), lvl, false);
        verify_roundtrip(terrain.data(), terrain.size(), lvl, true);
    }

    // 64 KiB high-entropy PRNG buffer
    const auto noise = make_prng_64k();
    verify_roundtrip(noise.data(), noise.size(), 6, false);
    verify_roundtrip(noise.data(), noise.size(), 6, true);

    // Corruption & header rejection tests
    size_t zsz = 0, gsz = 0, dummy = 0;
    BytesPtr zvalid{st_deflate_zlib(rle.data(), rle.size(), 6, &zsz)};
    BytesPtr gvalid{st_deflate_gzip(rle.data(), rle.size(), 6, &gsz)};
    CHECK(zvalid && zsz >= 6);
    CHECK(gvalid && gsz >= 18);

    if (zvalid && zsz >= 6) {
        std::vector<uint8_t> bad(zvalid.get(), zvalid.get() + zsz);
        bad[0] = 0x79; // invalid CM != 8
        CHECK(st_inflate_zlib(bad.data(), bad.size(), &dummy) == nullptr);

        bad.assign(zvalid.get(), zvalid.get() + zsz);
        bad[1] ^= 0x01; // bad FCHECK
        CHECK(st_inflate_zlib(bad.data(), bad.size(), &dummy) == nullptr);

        // FDICT flag set (0x20) with valid FCHECK: 0x78BB % 31 == 0
        std::vector<uint8_t> fdict = {0x78, 0xBB, 0x00, 0x00, 0x00, 0x01, 0x03, 0x00, 0x00, 0x00, 0x00, 0x01};
        CHECK(st_inflate_zlib(fdict.data(), fdict.size(), &dummy) == nullptr);

        // Truncated Zlib stream
        CHECK(st_inflate_zlib(zvalid.get(), zsz - 1, &dummy) == nullptr);
        CHECK(st_inflate_zlib(zvalid.get(), 4, &dummy) == nullptr);

        // Corrupted Adler-32 trailer
        bad.assign(zvalid.get(), zvalid.get() + zsz);
        bad[zsz - 1] ^= 0xFFu;
        CHECK(st_inflate_zlib(bad.data(), bad.size(), &dummy) == nullptr);
    }

    if (gvalid && gsz >= 18) {
        std::vector<uint8_t> bad(gvalid.get(), gvalid.get() + gsz);
        bad[0] = 0x1E; // bad gzip magic
        CHECK(st_inflate_gzip(bad.data(), bad.size(), &dummy) == nullptr);

        bad.assign(gvalid.get(), gvalid.get() + gsz);
        bad[3] = 0xE0; // reserved FLG bits
        CHECK(st_inflate_gzip(bad.data(), bad.size(), &dummy) == nullptr);

        // Truncated Gzip stream
        CHECK(st_inflate_gzip(gvalid.get(), gsz - 1, &dummy) == nullptr);
        CHECK(st_inflate_gzip(gvalid.get(), 10, &dummy) == nullptr);

        // Corrupted CRC-32 (offset gsz - 8)
        bad.assign(gvalid.get(), gvalid.get() + gsz);
        bad[gsz - 8] ^= 0x01u;
        CHECK(st_inflate_gzip(bad.data(), bad.size(), &dummy) == nullptr);

        // Corrupted ISIZE (offset gsz - 4)
        bad.assign(gvalid.get(), gvalid.get() + gsz);
        bad[gsz - 1] ^= 0x01u;
        CHECK(st_inflate_gzip(bad.data(), bad.size(), &dummy) == nullptr);
    }
}

void test_nbt_tags_and_api() {
    CHECK(st_nbt_type_of(nullptr) == ST_TAG_END);

    NbtPtr root{st_nbt_new_compound()};
    CHECK(root && st_nbt_type_of(root.get()) == ST_TAG_COMPOUND);

    const int8_t raw_bytes[] = {10, -20, 30, -128, 127};
    CHECK(st_nbt_compound_set(root.get(), "b", st_nbt_new_byte(-42)));
    CHECK(st_nbt_compound_set(root.get(), "s", st_nbt_new_short(-12345)));
    CHECK(st_nbt_compound_set(root.get(), "i", st_nbt_new_int(0x12345678)));
    CHECK(st_nbt_compound_set(root.get(), "l", st_nbt_new_long(-9876543210123LL)));
    CHECK(st_nbt_compound_set(root.get(), "f", st_nbt_new_float(3.25f)));
    CHECK(st_nbt_compound_set(root.get(), "d", st_nbt_new_double(-1234.5625)));
    CHECK(st_nbt_compound_set(root.get(), "ba", st_nbt_new_byte_array(raw_bytes, 5)));
    CHECK(st_nbt_compound_set(root.get(), "ba0", st_nbt_new_byte_array(nullptr, 0)));
    CHECK(st_nbt_compound_set(root.get(), "str", st_nbt_new_string("Hello b1.7.3")));

    // Empty TAG_List type adoption on first append & strict mismatch rejection
    st_nbt* list = st_nbt_new_list(ST_TAG_END);
    CHECK(list && st_nbt_list_elem_type(list) == ST_TAG_END);
    CHECK(st_nbt_list_append(list, st_nbt_new_string("one")));
    CHECK(st_nbt_list_elem_type(list) == ST_TAG_STRING);
    CHECK(st_nbt_list_append(list, st_nbt_new_string("two")));
    CHECK(st_nbt_list_count(list) == 2);

    NbtPtr bad_item{st_nbt_new_int(99)};
    CHECK(!st_nbt_list_append(list, bad_item.get())); // caller retains ownership on failure
    CHECK(st_nbt_list_count(list) == 2);
    CHECK(st_nbt_compound_set(root.get(), "list", list));

    NbtPtr sub{st_nbt_new_compound()};
    CHECK(st_nbt_compound_set(sub.get(), "k1", st_nbt_new_byte(1)));
    CHECK(st_nbt_compound_set(sub.get(), "k2", st_nbt_new_byte(2)));
    CHECK(st_nbt_compound_set(sub.get(), "k3", st_nbt_new_byte(3)));

    // Replace existing key without leak and preserving order
    CHECK(st_nbt_compound_set(sub.get(), "k2", st_nbt_new_int(222)));
    CHECK(st_nbt_compound_count(sub.get()) == 3);
    const char* key_at = nullptr;
    st_nbt* val_at = st_nbt_compound_at(sub.get(), 1, &key_at);
    CHECK(key_at && std::strcmp(key_at, "k2") == 0);
    CHECK(st_nbt_type_of(val_at) == ST_TAG_INT && st_nbt_get_int(val_at, 0) == 222);

    CHECK(st_nbt_compound_has(sub.get(), "k1"));
    CHECK(st_nbt_compound_remove(sub.get(), "k1"));
    CHECK(!st_nbt_compound_has(sub.get(), "k1"));
    CHECK(!st_nbt_compound_remove(sub.get(), "k1"));
    CHECK(st_nbt_compound_count(sub.get()) == 2);
    CHECK(st_nbt_compound_set(root.get(), "sub", sub.release()));

    // In-place mutation via st_nbt_byte_array_mut
    int32_t ba_len = 0;
    int8_t* mut_ba = st_nbt_byte_array_mut(st_nbt_compound_get(root.get(), "ba"), &ba_len);
    CHECK(mut_ba != nullptr && ba_len == 5);
    if (mut_ba) mut_ba[2] = 77;

    // Deep clone independence
    NbtPtr cloned{st_nbt_clone(root.get())};
    CHECK(cloned != nullptr);
    CHECK(st_nbt_compound_set(cloned.get(), "b", st_nbt_new_byte(99)));
    CHECK(st_nbt_get_byte(st_nbt_compound_get(root.get(), "b"), 0) == -42);

    // Serialize & deserialize round-trip
    size_t nbt_sz = 0;
    BytesPtr bytes{st_nbt_write(root.get(), "LevelRoot", &nbt_sz)};
    CHECK(bytes != nullptr && nbt_sz > 0);

    char* raw_rname = nullptr;
    NbtPtr parsed{st_nbt_read(bytes.get(), nbt_sz, &raw_rname)};
    CStrPtr rname{raw_rname};
    CHECK(parsed != nullptr && rname != nullptr);
    if (rname) CHECK(std::strcmp(rname.get(), "LevelRoot") == 0);

    CHECK(st_nbt_get_byte(st_nbt_compound_get(parsed.get(), "b"), 0) == -42);
    CHECK(st_nbt_get_short(st_nbt_compound_get(parsed.get(), "s"), 0) == -12345);
    CHECK(st_nbt_get_int(st_nbt_compound_get(parsed.get(), "i"), 0) == 0x12345678);
    CHECK(st_nbt_get_long(st_nbt_compound_get(parsed.get(), "l"), 0) == -9876543210123LL);
    CHECK(st_nbt_get_float(st_nbt_compound_get(parsed.get(), "f"), 0.0f) == 3.25f);
    CHECK(st_nbt_get_double(st_nbt_compound_get(parsed.get(), "d"), 0.0) == -1234.5625);
    CHECK(std::strcmp(st_nbt_get_string(st_nbt_compound_get(parsed.get(), "str")), "Hello b1.7.3") == 0);

    int32_t out_ba_len = -1;
    const int8_t* ro_ba = st_nbt_get_byte_array(st_nbt_compound_get(parsed.get(), "ba"), &out_ba_len);
    CHECK(ro_ba != nullptr && out_ba_len == 5 && ro_ba[2] == 77);
    const int8_t* ro_ba0 = st_nbt_get_byte_array(st_nbt_compound_get(parsed.get(), "ba0"), &out_ba_len);
    CHECK(ro_ba0 != nullptr && out_ba_len == 0);

    st_nbt* parsed_list = st_nbt_compound_get(parsed.get(), "list");
    CHECK(st_nbt_list_count(parsed_list) == 2);
    CHECK(std::strcmp(st_nbt_get_string(st_nbt_list_get(parsed_list, 1)), "two") == 0);
}

void test_mutf8_and_validation() {
    // Embedded NUL via MUTF-8 wire (0xC0 0x80) -> internal NUL -> re-serialized as 0xC0 0x80
    const uint8_t mutf8_wire[] = {
        0x0A, 0x00, 0x00,                   // TAG_Compound ""
        0x08, 0x00, 0x01, 'k',              // TAG_String "k"
        0x00, 0x04, 'a', 0xC0, 0x80, 'b',   // MUTF-8 "a\0b"
        0x00                                // TAG_End
    };
    NbtPtr nul_tree{st_nbt_read(mutf8_wire, sizeof(mutf8_wire), nullptr)};
    CHECK(nul_tree != nullptr);
    if (nul_tree) {
        size_t out_sz = 0;
        BytesPtr rewire{st_nbt_write(nul_tree.get(), "", &out_sz)};
        CHECK(rewire && out_sz == sizeof(mutf8_wire));
        if (rewire && out_sz == sizeof(mutf8_wire)) {
            CHECK(std::memcmp(rewire.get(), mutf8_wire, sizeof(mutf8_wire)) == 0);
        }
    }

    // Supplementary emoji U+1F600 -> 6-byte CESU-8 surrogate pair on wire
    NbtPtr emoji_root{st_nbt_new_compound()};
    const char* emoji_u8 = "\xF0\x9F\x98\x80";
    CHECK(st_nbt_compound_set(emoji_root.get(), "e", st_nbt_new_string(emoji_u8)));
    size_t esz = 0;
    BytesPtr ewire{st_nbt_write(emoji_root.get(), "", &esz)};
    CHECK(ewire != nullptr);
    const uint8_t cesu8_expect[] = {0xED, 0xA0, 0xBD, 0xED, 0xB8, 0x80};
    if (ewire) CHECK(contains_bytes(ewire.get(), esz, cesu8_expect, sizeof(cesu8_expect)));

    NbtPtr emoji_parsed{st_nbt_read(ewire.get(), esz, nullptr)};
    CHECK(emoji_parsed != nullptr);
    if (emoji_parsed) {
        const char* s = st_nbt_get_string(st_nbt_compound_get(emoji_parsed.get(), "e"));
        CHECK(s && std::strcmp(s, emoji_u8) == 0);
    }

    // Reject Anvil TAG_Int_Array (11)
    const uint8_t int_array_wire[] = {
        0x0A, 0x00, 0x00,
        0x0B, 0x00, 0x01, 'a', 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x2A,
        0x00
    };
    CHECK(st_nbt_read(int_array_wire, sizeof(int_array_wire), nullptr) == nullptr);

    // Reject nesting depth > 512 (513 nested compounds)
    std::vector<uint8_t> deep;
    deep.push_back(0x0A); deep.push_back(0x00); deep.push_back(0x00);
    for (int d = 1; d < 513; ++d) {
        deep.push_back(0x0A); deep.push_back(0x00); deep.push_back(0x01); deep.push_back('x');
    }
    for (int d = 0; d < 513; ++d) deep.push_back(0x00);
    CHECK(st_nbt_read(deep.data(), deep.size(), nullptr) == nullptr);

    // Reject truncated mid-stream NBT (compound, list, byte_array, string)
    const uint8_t trunc_compound[] = {0x0A, 0x00, 0x00, 0x01, 0x00, 0x01, 'a'};
    const uint8_t trunc_list[]     = {0x0A, 0x00, 0x00, 0x09, 0x00, 0x01, 'l', 0x03, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01};
    const uint8_t trunc_ba[]       = {0x0A, 0x00, 0x00, 0x07, 0x00, 0x01, 'b', 0x00, 0x00, 0x00, 0x05, 0x01, 0x02};
    const uint8_t trunc_str[]      = {0x0A, 0x00, 0x00, 0x08, 0x00, 0x01, 's', 0x00, 0x05, 'a', 'b'};
    CHECK(st_nbt_read(trunc_compound, sizeof(trunc_compound), nullptr) == nullptr);
    CHECK(st_nbt_read(trunc_list, sizeof(trunc_list), nullptr) == nullptr);
    CHECK(st_nbt_read(trunc_ba, sizeof(trunc_ba), nullptr) == nullptr);
    CHECK(st_nbt_read(trunc_str, sizeof(trunc_str), nullptr) == nullptr);
}

void test_nbt_file_io() {
    const fs::path tmp = get_test_tmp_dir();
    const fs::path gz_path  = tmp / "nbt_test_gzip.dat";
    const fs::path zl_path  = tmp / "nbt_test_zlib.dat";
    const fs::path raw_path = tmp / "nbt_test_raw.nbt";

    NbtPtr tree{st_nbt_new_compound()};
    CHECK(st_nbt_compound_set(tree.get(), "seed", st_nbt_new_long(424242LL)));
    CHECK(st_nbt_compound_set(tree.get(), "name", st_nbt_new_string("FileAutoDetect")));

    CHECK(st_nbt_write_file(gz_path.string().c_str(), tree.get(), "Data", ST_COMP_GZIP));
    CHECK(st_nbt_write_file(zl_path.string().c_str(), tree.get(), "Data", ST_COMP_ZLIB));

    size_t raw_sz = 0;
    BytesPtr raw_bytes{st_nbt_write(tree.get(), "Data", &raw_sz)};
    CHECK(raw_bytes != nullptr && raw_sz > 0);
    if (raw_bytes) {
        std::ofstream ofs(raw_path, std::ios::binary);
        ofs.write(reinterpret_cast<const char*>(raw_bytes.get()), static_cast<std::streamsize>(raw_sz));
        CHECK(ofs.good());
    }

    auto check_magic = [](const fs::path& p, uint8_t b0, int b1) {
        std::ifstream ifs(p, std::ios::binary);
        uint8_t hdr[2] = {0, 0};
        ifs.read(reinterpret_cast<char*>(hdr), 2);
        CHECK(ifs.good());
        CHECK(hdr[0] == b0);
        if (b1 >= 0) CHECK(hdr[1] == static_cast<uint8_t>(b1));
    };
    check_magic(gz_path, 0x1Fu, 0x8Bu);
    check_magic(zl_path, 0x78u, -1);
    check_magic(raw_path, 0x0Au, -1);

    const fs::path paths[] = {gz_path, zl_path, raw_path};
    for (const auto& p : paths) {
        char* rname_raw = nullptr;
        NbtPtr loaded{st_nbt_read_file(p.string().c_str(), &rname_raw)};
        CStrPtr rname{rname_raw};
        CHECK(loaded != nullptr);
        CHECK(rname && std::strcmp(rname.get(), "Data") == 0);
        if (loaded) {
            CHECK(st_nbt_get_long(st_nbt_compound_get(loaded.get(), "seed"), 0) == 424242LL);
            const char* nm = st_nbt_get_string(st_nbt_compound_get(loaded.get(), "name"));
            CHECK(nm && std::strcmp(nm, "FileAutoDetect") == 0);
        }
        std::error_code ec;
        fs::remove(p, ec);
    }
}

} // namespace

int main() {
    test_checksums();
    test_compression_roundtrips_and_errors();
    test_nbt_tags_and_api();
    test_mutf8_and_validation();
    test_nbt_file_io();

    if (g_failures == 0) {
        std::printf("PASS: test_compression_nbt\n");
        return 0;
    }
    std::fprintf(stderr, "FAILED: %d check(s) in test_compression_nbt\n", g_failures);
    return 1;
}
