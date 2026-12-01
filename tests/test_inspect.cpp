#include "storage.h"

#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <string>
#include <system_error>

namespace {

namespace fs = std::filesystem;

struct BytesGuard { void* p = nullptr; ~BytesGuard() { st_release_bytes(p); } };
struct NbtGuard { st_nbt* p = nullptr; ~NbtGuard() { st_nbt_destroy(p); } };
struct RegionGuard { st_region* p = nullptr; ~RegionGuard() { st_region_close(p); } };
struct ChunkGuard { st_chunk_data d{}; ~ChunkGuard() { st_chunk_destroy(&d); } };

fs::path get_tmp_dir() {
    fs::path dir = fs::exists("CMakeCache.txt") ? fs::path("test_tmp") : fs::path("build/test_tmp");
    fs::create_directories(dir);
    return dir;
}

bool check_ok(bool cond, const char* what) {
    if (!cond) {
        std::cerr << "  [FAIL] " << what << " (last_error: " << st_last_error() << ")\n";
        return false;
    }
    return true;
}

void print_banner(const char* title) {
    std::cout << "\n+======================================================================+\n"
              << "| " << std::left << std::setw(68) << title << " |\n"
              << "+======================================================================+\n" << std::right;
}

void print_hex_dump(const char* label, const uint8_t* data, size_t len, size_t max_bytes) {
    size_t show = (len < max_bytes) ? len : max_bytes;
    std::cout << "  " << label << " (" << len << " bytes, showing " << show << "):\n";
    for (size_t off = 0; off < show; off += 16) {
        std::cout << "    " << std::hex << std::setw(4) << std::setfill('0') << off << " : ";
        for (size_t i = 0; i < 16; ++i) {
            if (off + i < show) std::cout << std::setw(2) << static_cast<unsigned>(data[off + i]) << ' ';
            else std::cout << "   ";
        }
        std::cout << " |";
        for (size_t i = 0; i < 16 && off + i < show; ++i) {
            uint8_t c = data[off + i];
            std::cout << ((c >= 32 && c < 127) ? static_cast<char>(c) : '.');
        }
        std::cout << "|\n";
    }
    std::cout << std::dec << std::setfill(' ');
    if (len > show) std::cout << "    ... (" << (len - show) << " more bytes omitted)\n";
}

const char* tag_type_name(st_nbt_type t) {
    static const char* const kNames[] = {
        "TAG_End", "TAG_Byte", "TAG_Short", "TAG_Int", "TAG_Long", "TAG_Float",
        "TAG_Double", "TAG_Byte_Array", "TAG_String", "TAG_List", "TAG_Compound"
    };
    size_t idx = static_cast<size_t>(t);
    return (idx < sizeof(kNames) / sizeof(kNames[0])) ? kNames[idx] : "TAG_Unknown";
}

void print_nbt_tree(const st_nbt* tag, const char* name, int depth) {
    if (!tag) return;
    st_nbt_type t = st_nbt_type_of(tag);
    std::cout << "  " << std::string(static_cast<size_t>(depth) * 2U, ' ') << tag_type_name(t);
    if (name) std::cout << "('" << name << "')";
    switch (t) {
        case ST_TAG_BYTE:   std::cout << " = " << static_cast<int>(st_nbt_get_byte(tag, 0)) << '\n'; break;
        case ST_TAG_SHORT:  std::cout << " = " << st_nbt_get_short(tag, 0) << '\n'; break;
        case ST_TAG_INT:    std::cout << " = " << st_nbt_get_int(tag, 0) << '\n'; break;
        case ST_TAG_LONG:   std::cout << " = " << st_nbt_get_long(tag, 0) << "LL\n"; break;
        case ST_TAG_FLOAT:  std::cout << " = " << st_nbt_get_float(tag, 0.0f) << "f\n"; break;
        case ST_TAG_DOUBLE: std::cout << " = " << st_nbt_get_double(tag, 0.0) << '\n'; break;
        case ST_TAG_STRING: {
            const char* s = st_nbt_get_string(tag);
            std::cout << " = \"" << (s ? s : "") << "\"\n";
            break;
        }
        case ST_TAG_BYTE_ARRAY: {
            int32_t cnt = 0;
            const int8_t* arr = st_nbt_get_byte_array(tag, &cnt);
            std::cout << " [" << cnt << " bytes] {";
            for (int32_t i = 0; i < cnt && i < 8; ++i) {
                if (i > 0) std::cout << ' ';
                std::cout << std::hex << std::setw(2) << std::setfill('0')
                          << static_cast<unsigned>(static_cast<uint8_t>(arr[i]));
            }
            std::cout << std::dec << std::setfill(' ') << (cnt > 8 ? " ..." : "") << "}\n";
            break;
        }
        case ST_TAG_LIST: {
            size_t n = st_nbt_list_count(tag);
            std::cout << " [" << n << " x " << tag_type_name(st_nbt_list_elem_type(tag)) << "]\n";
            for (size_t i = 0; i < n; ++i) {
                std::string lbl = "[" + std::to_string(i) + "]";
                print_nbt_tree(st_nbt_list_get(tag, i), lbl.c_str(), depth + 1);
            }
            break;
        }
        case ST_TAG_COMPOUND: {
            size_t n = st_nbt_compound_count(tag);
            std::cout << " {" << n << " entries}\n";
            for (size_t i = 0; i < n; ++i) {
                const char* key = nullptr;
                st_nbt* child = st_nbt_compound_at(tag, i, &key);
                print_nbt_tree(child, key ? key : "", depth + 1);
            }
            break;
        }
        case ST_TAG_END: std::cout << '\n'; break;
    }
}

bool run_view_compression(const std::string& text) {
    print_banner("[1] COMPRESSION & CHECKSUM TELEMETRY (RFC 1950/1951/1952)");
    const auto* raw = reinterpret_cast<const uint8_t*>(text.data());
    size_t raw_len = text.size();
    uint32_t crc = st_crc32(0, raw, raw_len);
    uint32_t adler = st_adler32(1, raw, raw_len);

    size_t z_len = 0, g_len = 0, zi_len = 0, gi_len = 0;
    uint8_t* z_buf = st_deflate_zlib(raw, raw_len, 6, &z_len);
    BytesGuard zg{z_buf};
    uint8_t* g_buf = st_deflate_gzip(raw, raw_len, 6, &g_len);
    BytesGuard gg{g_buf};
    if (!check_ok(z_buf && z_len >= 6 && z_buf[0] == 0x78 && g_buf && g_len >= 18 &&
                  g_buf[0] == 0x1F && g_buf[1] == 0x8B, "deflate zlib/gzip")) return false;

    uint8_t* zi_buf = st_inflate_zlib(z_buf, z_len, &zi_len);
    BytesGuard zig{zi_buf};
    uint8_t* gi_buf = st_inflate_gzip(g_buf, g_len, &gi_len);
    BytesGuard gig{gi_buf};
    if (!check_ok(zi_buf && zi_len == raw_len && (raw_len == 0 || std::memcmp(zi_buf, raw, raw_len) == 0) &&
                  gi_buf && gi_len == raw_len && (raw_len == 0 || std::memcmp(gi_buf, raw, raw_len) == 0),
                  "inflate zlib/gzip round-trip")) return false;

    double z_rat = raw_len ? (100.0 * static_cast<double>(z_len) / static_cast<double>(raw_len)) : 0.0;
    double g_rat = raw_len ? (100.0 * static_cast<double>(g_len) / static_cast<double>(raw_len)) : 0.0;
    std::cout << "  Input Length : " << raw_len << " bytes\n"
              << "  CRC-32       : 0x" << std::hex << std::uppercase << std::setw(8) << std::setfill('0') << crc << '\n'
              << "  Adler-32     : 0x" << std::setw(8) << adler << std::dec << std::nouppercase << std::setfill(' ') << '\n'
              << "  +--------+------------+----------+--------------+\n"
              << "  | Stream | Compressed | Ratio    | Round-Trip   |\n"
              << "  +--------+------------+----------+--------------+\n"
              << "  | Zlib   | " << std::setw(10) << z_len << " | " << std::setw(7) << std::fixed << std::setprecision(1) << z_rat << "% | PASS (Adler) |\n"
              << "  | Gzip   | " << std::setw(10) << g_len << " | " << std::setw(7) << g_rat << "% | PASS (CRC32) |\n"
              << "  +--------+------------+----------+--------------+\n"
              << std::defaultfloat << std::setprecision(6);
    print_hex_dump("Zlib Stream", z_buf, z_len, 48);
    print_hex_dump("Gzip Stream", g_buf, g_len, 48);
    return true;
}

bool run_view_nbt() {
    print_banner("[2] LIVE BIG-ENDIAN NBT TREE INSPECTOR (TAGS 0..10)");
    NbtGuard root{st_nbt_new_compound()};
    st_nbt* pos_list = st_nbt_new_list(ST_TAG_DOUBLE);
    st_nbt* tile = st_nbt_new_compound();
    if (!check_ok(root.p && pos_list && tile, "allocate NBT nodes")) {
        st_nbt_destroy(pos_list);
        st_nbt_destroy(tile);
        return false;
    }

    const int8_t sample_bytes[8] = {64, 65, 66, 65, 64, 63, 62, 62};
    bool ok = st_nbt_list_append(pos_list, st_nbt_new_double(12.5)) &&
              st_nbt_list_append(pos_list, st_nbt_new_double(65.0)) &&
              st_nbt_list_append(pos_list, st_nbt_new_double(-34.25)) &&
              st_nbt_compound_set(tile, "id", st_nbt_new_string("Sign")) &&
              st_nbt_compound_set(tile, "x", st_nbt_new_int(10)) &&
              st_nbt_compound_set(tile, "y", st_nbt_new_int(64)) &&
              st_nbt_compound_set(tile, "z", st_nbt_new_int(-5)) &&
              st_nbt_compound_set(tile, "Text1", st_nbt_new_string("Beta 1.7.3")) &&
              st_nbt_compound_set(root.p, "Protocol", st_nbt_new_byte(14)) &&
              st_nbt_compound_set(root.p, "Health", st_nbt_new_short(20)) &&
              st_nbt_compound_set(root.p, "Version", st_nbt_new_int(ST_MCREGION_VERSION)) &&
              st_nbt_compound_set(root.p, "Seed", st_nbt_new_long(-1778832494LL)) &&
              st_nbt_compound_set(root.p, "Yaw", st_nbt_new_float(-45.5f)) &&
              st_nbt_compound_set(root.p, "PosY", st_nbt_new_double(64.625)) &&
              st_nbt_compound_set(root.p, "HeightSample", st_nbt_new_byte_array(sample_bytes, 8)) &&
              st_nbt_compound_set(root.p, "Greeting", st_nbt_new_string("MUTF-8 \xC2\xA7" "aOK")) &&
              st_nbt_compound_set(root.p, "Pos", pos_list) &&
              st_nbt_compound_set(root.p, "TileEntity", tile);
    if (!check_ok(ok, "populate NBT tree")) return false;

    size_t bin_len = 0;
    uint8_t* bin = st_nbt_write(root.p, "InspectRoot", &bin_len);
    BytesGuard bg{bin};
    char* out_name = nullptr;
    NbtGuard parsed{bin ? st_nbt_read(bin, bin_len, &out_name) : nullptr};
    BytesGuard ng{out_name};
    if (!check_ok(bin && parsed.p && out_name && std::strcmp(out_name, "InspectRoot") == 0,
                  "st_nbt_write / st_nbt_read")) return false;

    fs::path nbt_path = get_tmp_dir() / "inspect_sample.nbt";
    std::string nbt_str = nbt_path.string();
    char* disk_name = nullptr;
    if (!check_ok(st_nbt_write_file(nbt_str.c_str(), root.p, "InspectRoot", ST_COMP_GZIP), "st_nbt_write_file")) return false;
    NbtGuard disk{st_nbt_read_file(nbt_str.c_str(), &disk_name)};
    BytesGuard dng{disk_name};
    if (!check_ok(disk.p && disk_name &&
                  st_nbt_get_int(st_nbt_compound_get(disk.p, "Version"), 0) == ST_MCREGION_VERSION &&
                  st_nbt_get_long(st_nbt_compound_get(disk.p, "Seed"), 0) == -1778832494LL,
                  "st_nbt_read_file verify")) return false;

    std::cout << "  Root Name: \"" << out_name << "\" | Uncompressed: " << bin_len << " bytes\n";
    print_nbt_tree(parsed.p, out_name, 0);
    print_hex_dump("Big-Endian NBT Payload", bin, bin_len, 80);
    std::cout << "  Disk Gzip NBT Verified: " << nbt_str << " (" << fs::file_size(nbt_path) << " bytes)\n";
    return true;
}

inline size_t block_idx(int x, int y, int z) { return static_cast<size_t>((x * 16 + z) * 128 + y); }
inline size_t height_idx(int x, int z) { return static_cast<size_t>(z * 16 + x); }

inline void set_nibble(uint8_t* arr, int x, int y, int z, uint8_t val) {
    size_t idx = block_idx(x, y, z);
    size_t bi = idx >> 1U;
    arr[bi] = ((idx & 1U) == 0U) ? static_cast<uint8_t>((arr[bi] & 0xF0U) | (val & 0x0FU))
                                 : static_cast<uint8_t>((arr[bi] & 0x0FU) | ((val & 0x0FU) << 4U));
}

char block_glyph(uint8_t id) {
    switch (id) {
        case 0: return '.';  case 1: return 'S';  case 2: return 'G';
        case 3: return 'd';  case 7: return '#';  case 9: return '~';
        case 17: return '|'; case 18: return '*'; case 89: return '@';
        default: return '?';
    }
}

void build_synthetic_chunk(st_chunk_data& c) {
    std::memset(&c, 0, sizeof(c));
    c.last_update = 123456;
    c.terrain_populated = true;

    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            int surf = (x < 7) ? (67 - x / 2) : (x < 10 ? 63 - (x - 6) : (x < 15 ? 58 : 63));
            if (z < 5 || z > 11) surf = (surf < 62) ? 62 : surf;
            for (int y = 0; y <= surf; ++y) {
                uint8_t blk = 1;
                if (y == 0 || (y <= 2 && ((x + z + y) % 3 == 0))) blk = 7;
                else if (y == surf) blk = (surf >= 62) ? 2 : 3;
                else if (y >= surf - 3) blk = 3;
                c.blocks[block_idx(x, y, z)] = blk;
            }
            for (int y = surf + 1; y <= 62; ++y) c.blocks[block_idx(x, y, z)] = 9;
        }
    }

    const int tree_base = 66;
    for (int y = tree_base; y <= tree_base + 4; ++y) c.blocks[block_idx(4, y, 8)] = 17;
    for (int lx = 2; lx <= 6; ++lx) {
        for (int lz = 6; lz <= 10; ++lz) {
            for (int ly = tree_base + 3; ly <= tree_base + 6; ++ly) {
                int dist = std::abs(lx - 4) + std::abs(lz - 8);
                if (dist <= (ly <= tree_base + 4 ? 3 : 2) && c.blocks[block_idx(lx, ly, lz)] == 0)
                    c.blocks[block_idx(lx, ly, lz)] = 18;
            }
        }
    }

    c.blocks[block_idx(11, 59, 8)] = 89;
    c.blocks[block_idx(12, 59, 8)] = 89;
    set_nibble(c.block_light, 11, 60, 8, 15);
    set_nibble(c.block_light, 12, 60, 8, 15);

    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            int top = 0;
            for (int y = 127; y >= 0; --y) {
                if (c.blocks[block_idx(x, y, z)] != 0) { top = y + 1; break; }
            }
            c.height_map[height_idx(x, z)] = static_cast<uint8_t>(top > 127 ? 127 : top);
            for (int y = top; y < 128; ++y) set_nibble(c.sky_light, x, y, z, 15);
        }
    }

    c.entities = st_nbt_new_list(ST_TAG_COMPOUND);
    c.tile_entities = st_nbt_new_list(ST_TAG_COMPOUND);
    if (st_nbt* chest = st_nbt_new_compound()) {
        st_nbt_compound_set(chest, "id", st_nbt_new_string("Chest"));
        st_nbt_compound_set(chest, "x", st_nbt_new_int(6));
        st_nbt_compound_set(chest, "y", st_nbt_new_int(65));
        st_nbt_compound_set(chest, "z", st_nbt_new_int(8));
        if (c.tile_entities) st_nbt_list_append(c.tile_entities, chest);
        else st_nbt_destroy(chest);
    }
}

bool run_view_chunk_region() {
    print_banner("[3] BETA 1.7.3 CHUNK SLICE (Y=0..80) & 32x32 REGION HEATMAP");
    fs::path mcr_path = get_tmp_dir() / "r.0.0.mcr";
    std::error_code ec;
    fs::remove(mcr_path, ec);

    ChunkGuard orig{};
    build_synthetic_chunk(orig.d);
    NbtGuard chunk_nbt{st_chunk_to_nbt(&orig.d)};
    if (!check_ok(chunk_nbt.p != nullptr, "st_chunk_to_nbt")) return false;

    std::string mcr_str = mcr_path.string();
    {
        RegionGuard reg{st_region_open(mcr_str.c_str(), true)};
        if (!check_ok(reg.p && st_region_write_chunk_nbt(reg.p, 0, 0, chunk_nbt.p, 1700000100U) &&
                      st_region_write_chunk_nbt(reg.p, 1, 0, chunk_nbt.p, 1700000101U) &&
                      st_region_write_chunk_nbt(reg.p, 3, 2, chunk_nbt.p, 1700000102U),
                      "write region chunks")) return false;
    }

    int32_t rx = 0, rz = 0; int lx = 0, lz = 0;
    st_world_to_region(-1, -33, &rx, &rz, &lx, &lz);
    if (!check_ok(rx == -1 && rz == -2 && lx == 31 && lz == 31, "st_world_to_region")) return false;

    RegionGuard reg{st_region_open(mcr_str.c_str(), false)};
    NbtGuard loaded_nbt{reg.p && st_region_has_chunk(reg.p, 0, 0) ? st_region_read_chunk_nbt(reg.p, 0, 0) : nullptr};
    ChunkGuard rel{};
    if (!check_ok(loaded_nbt.p && st_chunk_from_nbt(loaded_nbt.p, &rel.d), "reload chunk from .mcr")) return false;

    bool match = rel.d.x_pos == 0 && rel.d.z_pos == 0 && rel.d.terrain_populated &&
                 std::memcmp(orig.d.blocks, rel.d.blocks, ST_CHUNK_BLOCKS_SIZE) == 0 &&
                 std::memcmp(orig.d.data, rel.d.data, ST_CHUNK_NIBBLE_SIZE) == 0 &&
                 std::memcmp(orig.d.sky_light, rel.d.sky_light, ST_CHUNK_NIBBLE_SIZE) == 0 &&
                 std::memcmp(orig.d.block_light, rel.d.block_light, ST_CHUNK_NIBBLE_SIZE) == 0 &&
                 std::memcmp(orig.d.height_map, rel.d.height_map, ST_CHUNK_HEIGHTMAP_SIZE) == 0 &&
                 st_nbt_list_count(rel.d.tile_entities) == 1;
    if (!check_ok(match, "chunk XZY/ZX/nibble round-trip")) return false;

    std::cout << "  ASCII Cross-Section Slice (Z = 8, X = 0..15, Y = 80..0) [Reloaded]:\n"
              << "  Legend: #=Bedrock S=Stone d=Dirt G=Grass ~=Water |=Log *=Leaves @=Glow .=Air\n";
    for (int y = 80; y >= 0; --y) {
        if (y % 10 == 0 || y == 62) std::cout << "  Y=" << std::setw(2) << std::setfill('0') << y << " | ";
        else std::cout << "       | ";
        for (int x = 0; x < 16; ++x) std::cout << block_glyph(rel.d.blocks[block_idx(x, y, 8)]);
        std::cout << " |\n";
    }
    std::cout << std::setfill(' ') << "       +------------------+\n       X 0123456789ABCDEF  HeightMap(Z=8):";
    for (int x = 0; x < 16; ++x) std::cout << ' ' << static_cast<unsigned>(rel.d.height_map[height_idx(x, 8)]);

    std::cout << "\n\n  32x32 Region Sector Allocation Heatmap (r.0.0.mcr = "
              << fs::file_size(mcr_path) << " bytes):\n    X: 01234567890123456789012345678901\n";
    int alloc_cnt = 0, sec_total = 0;
    for (int cz = 0; cz < ST_REGION_DIM; ++cz) {
        std::cout << "  " << std::setw(2) << cz << " : ";
        for (int cx = 0; cx < ST_REGION_DIM; ++cx) {
            uint32_t off = 0; uint8_t cnt = 0;
            if (st_region_chunk_sector_info(reg.p, cx, cz, &off, &cnt) && cnt > 0) {
                ++alloc_cnt;
                sec_total += cnt;
                std::cout << (cnt < 10 ? static_cast<char>('0' + cnt) : '+');
            } else std::cout << '.';
        }
        std::cout << '\n';
    }
    std::cout << "  Summary: " << alloc_cnt << "/1024 chunks, " << sec_total
              << " data sectors (4KiB each), timestamp(0,0)=" << st_region_chunk_timestamp(reg.p, 0, 0) << '\n';
    return true;
}

bool run_view_level(int64_t seed, const std::string& world_name) {
    print_banner("[4] ATOMIC LEVEL.DAT & LEVEL.DAT_OLD BACKUP INSPECTOR");
    fs::path tmp = get_tmp_dir();
    fs::path lvl_path = tmp / "level.dat", old_path = tmp / "level.dat_old";
    std::error_code ec;
    fs::remove(lvl_path, ec);
    fs::remove(old_path, ec);

    st_level_data lvl{};
    lvl.random_seed = seed;
    lvl.spawn_x = 12; lvl.spawn_y = 66; lvl.spawn_z = -8;
    lvl.time = 5500; lvl.last_played = 1700000100000LL;
    lvl.version = ST_MCREGION_VERSION;
    std::snprintf(lvl.level_name, sizeof(lvl.level_name), "%s", world_name.c_str());
    lvl.rain_time = 12000; lvl.thunder_time = 24000;
    lvl.has_player = true;
    lvl.player.pos[0] = 12.5; lvl.player.pos[1] = 66.62; lvl.player.pos[2] = -8.25;
    lvl.player.motion[1] = -0.0784;
    lvl.player.rotation[0] = -90.0f; lvl.player.rotation[1] = 12.5f;
    lvl.player.on_ground = true; lvl.player.health = 20; lvl.player.air = 300; lvl.player.score = 420;
    lvl.player.inventory[0] = {278, 12, 1, 0};  lvl.player.inventory[1] = {50, 0, 64, 1};
    lvl.player.inventory[2] = {4, 0, 48, 2};    lvl.player.inventory[3] = {320, 0, 8, 8};
    lvl.player.inventory[4] = {306, 5, 1, 103}; lvl.player.inventory_count = 5;

    std::string lvl_str = lvl_path.string();
    if (!check_ok(st_level_save(lvl_str.c_str(), &lvl), "st_level_save (initial)")) return false;
    lvl.time = 6000;
    lvl.last_played = 1700000200000LL;
    if (!check_ok(st_level_save(lvl_str.c_str(), &lvl), "st_level_save (atomic rotation)")) return false;

    st_level_data rel{};
    if (!check_ok(st_level_load(lvl_str.c_str(), &rel), "st_level_load")) return false;
    bool ok = rel.random_seed == seed && rel.version == ST_MCREGION_VERSION &&
              std::strcmp(rel.level_name, lvl.level_name) == 0 && rel.time == 6000 &&
              rel.has_player && rel.player.health == 20 && rel.player.inventory_count == 5 &&
              rel.player.inventory[0].id == 278 && rel.player.inventory[4].slot == 103 &&
              fs::exists(lvl_path) && fs::exists(old_path);
    if (!check_ok(ok, "level.dat & level.dat_old round-trip")) return false;

    std::cout << "  World Name : " << rel.level_name << " (Version " << rel.version << ")\n"
              << "  Seed       : " << rel.random_seed << " | Spawn: (" << rel.spawn_x << ", "
              << rel.spawn_y << ", " << rel.spawn_z << ") | Time: " << rel.time << '\n'
              << "  Player Pos : (" << std::fixed << std::setprecision(2) << rel.player.pos[0] << ", "
              << rel.player.pos[1] << ", " << rel.player.pos[2] << ")" << std::defaultfloat
              << std::setprecision(6) << " | Health: " << rel.player.health << "/20 | Score: "
              << rel.player.score << '\n'
              << "  Inventory  : " << rel.player.inventory_count << " items\n"
              << "    +------+---------+-------+--------+\n"
              << "    | Slot | Item ID | Count | Damage |\n"
              << "    +------+---------+-------+--------+\n";
    for (size_t i = 0; i < rel.player.inventory_count; ++i) {
        const auto& it = rel.player.inventory[i];
        std::cout << "    | " << std::setw(4) << static_cast<int>(it.slot) << " | " << std::setw(7) << it.id
                  << " | " << std::setw(5) << static_cast<int>(it.count) << " | " << std::setw(6) << it.damage << " |\n";
    }
    std::cout << "    +------+---------+-------+--------+\n  Disk Status:\n"
              << "    level.dat     : PRESENT (" << fs::file_size(lvl_path) << " bytes, Gzip verified)\n"
              << "    level.dat_old : PRESENT (" << fs::file_size(old_path) << " bytes, atomic backup active)\n";
    return true;
}

bool read_line(const char* prompt, std::string& out) {
    std::cout << prompt << std::flush;
    return static_cast<bool>(std::getline(std::cin, out));
}

int run_interactive() {
    for (;;) {
        print_banner("MC-b173-Storage Visual Terminal Inspector");
        std::cout << "  [1] Compress & inspect custom text (Zlib / Gzip / CRC-32 / Adler-32)\n"
                  << "  [2] Build & inspect live Big-Endian NBT tree\n"
                  << "  [3] Synthesize b1.7.3 chunk -> r.0.0.mcr (Y=0..80 slice + 32x32 heatmap)\n"
                  << "  [4] Save & inspect atomic level.dat + level.dat_old backup\n"
                  << "  [0] Exit\n";
        std::string choice;
        if (!read_line("  Select option [0-4]: ", choice)) { std::cout << "\n  EOF received. Exiting cleanly.\n"; return 0; }
        size_t first = choice.find_first_not_of(" \t\r\n");
        char ch = (first == std::string::npos) ? '\0' : choice[first];
        if (ch == '0') { std::cout << "  Goodbye!\n"; return 0; }
        if (ch == '1') {
            std::string txt;
            if (!read_line("  Enter text (empty = default sample): ", txt)) return 0;
            run_view_compression(txt.empty() ? "Beta 1.7.3 McRegion Storage — Craft, Mine, Save, Reload!" : txt);
        } else if (ch == '2') {
            run_view_nbt();
        } else if (ch == '3') {
            run_view_chunk_region();
        } else if (ch == '4') {
            std::string seed_str, name;
            if (!read_line("  Enter Seed (empty = -1778832494): ", seed_str)) return 0;
            if (!read_line("  Enter World Name (empty = Glacier_b173): ", name)) return 0;
            int64_t seed = -1778832494LL;
            size_t s0 = seed_str.find_first_not_of(" \t\r\n");
            size_t s1 = seed_str.find_last_not_of(" \t\r\n");
            if (s0 != std::string::npos) {
                int64_t parsed = 0;
                const char* beg = seed_str.data() + s0;
                const char* end = seed_str.data() + s1 + 1;
                auto res = std::from_chars(beg, end, parsed);
                if (res.ec == std::errc{} && res.ptr == end) seed = parsed;
                else std::cout << "  Invalid integer seed; using default -1778832494.\n";
            }
            run_view_level(seed, name.empty() ? "Glacier_b173" : name);
        } else {
            std::cout << "  Unknown option. Please enter 0, 1, 2, 3, or 4.\n";
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--auto") == 0) {
        print_banner("MC-b173-Storage Visual Inspector [--auto]");
        bool ok = run_view_compression("Beta 1.7.3 McRegion Storage Engine! 0123456789ABCDEF") &&
                  run_view_nbt() && run_view_chunk_region() && run_view_level(-1778832494LL, "Glacier_b173");
        std::cout << "\n========================================================================\n"
                  << (ok ? "[PASS] All 4 diagnostic views & round-trip checks succeeded."
                         : "[FAIL] One or more diagnostic checks failed.")
                  << "\n========================================================================\n";
        return ok ? 0 : 1;
    }
    return run_interactive();
}
