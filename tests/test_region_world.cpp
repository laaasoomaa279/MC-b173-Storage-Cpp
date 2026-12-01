#include "storage.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK(cond) do {                                                                 \
    if (!(cond)) {                                                                       \
        std::fprintf(stderr, "FAIL [%s:%d]: %s (err='%s')\n",                            \
                     __FILE__, __LINE__, #cond, st_last_error());                        \
        ++g_failures;                                                                    \
    }                                                                                    \
} while (0)

using NbtPtr    = std::unique_ptr<st_nbt, decltype(&st_nbt_destroy)>;
using RegionPtr = std::unique_ptr<st_region, decltype(&st_region_close)>;
using BytesPtr  = std::unique_ptr<uint8_t, decltype(&st_release_bytes)>;

NbtPtr make_nbt(st_nbt* p = nullptr) noexcept { return NbtPtr(p, &st_nbt_destroy); }
RegionPtr make_region(st_region* r = nullptr) noexcept { return RegionPtr(r, &st_region_close); }
BytesPtr make_bytes(uint8_t* p = nullptr) noexcept { return BytesPtr(p, &st_release_bytes); }

struct ChunkGuard {
    std::unique_ptr<st_chunk_data> data{std::make_unique<st_chunk_data>()};
    ChunkGuard() { std::memset(data.get(), 0, sizeof(st_chunk_data)); }
    ~ChunkGuard() { st_chunk_destroy(data.get()); }
};

std::filesystem::path get_test_tmp_dir() {
    std::error_code ec;
    const std::filesystem::path dir =
        std::filesystem::exists("CMakeCache.txt", ec) ? "test_tmp" : "build/test_tmp";
    std::filesystem::create_directories(dir, ec);
    return dir;
}

void write_be32(uint8_t* dst, uint32_t v) noexcept {
    dst[0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    dst[2] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    dst[3] = static_cast<uint8_t>(v & 0xFFu);
}

std::vector<int8_t> make_entropy_payload(uint32_t seed, size_t len) {
    std::vector<int8_t> out(len);
    uint32_t x = seed ? seed : 0x12345678u;
    for (size_t i = 0; i < len; ++i) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        out[i] = static_cast<int8_t>(x & 0xFFu);
    }
    return out;
}

NbtPtr build_payload_chunk_nbt(int32_t id, uint32_t seed, size_t payload_len) {
    NbtPtr root = make_nbt(st_nbt_new_compound());
    NbtPtr level = make_nbt(st_nbt_new_compound());
    if (!root || !level) return make_nbt();
    const std::vector<int8_t> bytes = make_entropy_payload(seed, payload_len);
    st_nbt_compound_set(level.get(), "ChunkId", st_nbt_new_int(id));
    st_nbt_compound_set(level.get(), "Seed", st_nbt_new_int(static_cast<int32_t>(seed)));
    st_nbt_compound_set(level.get(), "Payload",
                        st_nbt_new_byte_array(bytes.data(), static_cast<int32_t>(bytes.size())));
    st_nbt_compound_set(root.get(), "Level", level.release());
    return root;
}

void verify_payload_chunk(st_region* r, int lx, int lz, int32_t expected_id,
                          uint32_t seed, size_t expected_len, uint32_t expected_ts) {
    CHECK(st_region_has_chunk(r, lx, lz));
    CHECK(st_region_chunk_timestamp(r, lx, lz) == expected_ts);
    NbtPtr nbt = make_nbt(st_region_read_chunk_nbt(r, lx, lz));
    CHECK(nbt != nullptr);
    if (!nbt) return;
    const st_nbt* lvl = st_nbt_compound_get(nbt.get(), "Level");
    CHECK(lvl != nullptr);
    if (!lvl) return;
    CHECK(st_nbt_get_int(st_nbt_compound_get(lvl, "ChunkId"), -1) == expected_id);
    CHECK(st_nbt_get_int(st_nbt_compound_get(lvl, "Seed"), 0) == static_cast<int32_t>(seed));
    int32_t got_len = 0;
    const int8_t* got_bytes = st_nbt_get_byte_array(st_nbt_compound_get(lvl, "Payload"), &got_len);
    CHECK(got_bytes != nullptr && got_len == static_cast<int32_t>(expected_len));
    if (got_bytes && got_len == static_cast<int32_t>(expected_len)) {
        const std::vector<int8_t> expected = make_entropy_payload(seed, expected_len);
        CHECK(std::memcmp(got_bytes, expected.data(), expected_len) == 0);
    }
}

void test_world_to_region() {
    struct Case { int32_t cx, cz, rx, rz; int lx, lz; };
    const Case cases[] = {
        {0, 0, 0, 0, 0, 0},
        {-1, -1, -1, -1, 31, 31},
        {-32, -32, -1, -1, 0, 0},
        {30, -3, 0, -1, 30, 29},
        {-33, 64, -2, 2, 31, 0},
    };
    for (const Case& c : cases) {
        int32_t rx = 999, rz = 999;
        int lx = 999, lz = 999;
        st_world_to_region(c.cx, c.cz, &rx, &rz, &lx, &lz);
        CHECK(rx == c.rx && rz == c.rz && lx == c.lx && lz == c.lz);
    }
}

void test_region_stress_and_reuse(const std::filesystem::path& tmp_dir) {
    const std::filesystem::path mcr_path = tmp_dir / "test_stress.mcr";
    std::error_code ec;
    std::filesystem::remove(mcr_path, ec);

    struct SlotSpec {
        int lx, lz;
        int32_t id;
        uint32_t seed;
        size_t len;
        uint32_t ts;
        bool alive;
    };
    std::vector<SlotSpec> specs;
    const size_t size_pattern[3] = {256, 5500, 9500};
    for (int i = 0; i < 16; ++i) {
        specs.push_back({(i % 4) * 7 + 1, (i / 4) * 7 + 2, i + 100,
                         0x9E3779B9u + static_cast<uint32_t>(i) * 17u,
                         size_pattern[i % 3], 1700000000u + static_cast<uint32_t>(i) * 137u, true});
    }

    {
        RegionPtr init = make_region(st_region_open(mcr_path.string().c_str(), true));
        CHECK(init != nullptr);
        if (!init) return;
    }
    CHECK(std::filesystem::file_size(mcr_path) == ST_REGION_HEADER_BYTES);

    {
        RegionPtr region = make_region(st_region_open(mcr_path.string().c_str(), false));
        CHECK(region != nullptr);
        if (!region) return;
        CHECK(!st_region_has_chunk(region.get(), 31, 31));
        CHECK(st_region_chunk_timestamp(region.get(), 31, 31) == 0);

        uint32_t off = 0;
        uint8_t cnt = 0;
        CHECK(!st_region_chunk_sector_info(region.get(), 31, 31, &off, &cnt));

        for (const SlotSpec& s : specs) {
            NbtPtr nbt = build_payload_chunk_nbt(s.id, s.seed, s.len);
            CHECK(st_region_write_chunk_nbt(region.get(), s.lx, s.lz, nbt.get(), s.ts));
            CHECK(st_region_has_chunk(region.get(), s.lx, s.lz));
            CHECK(st_region_chunk_timestamp(region.get(), s.lx, s.lz) == s.ts);
            CHECK(st_region_chunk_sector_info(region.get(), s.lx, s.lz, &off, &cnt));
            CHECK(off >= 2);
            if (s.len == 256) CHECK(cnt == 1);
            else if (s.len == 5500) CHECK(cnt == 2);
            else CHECK(cnt == 3);
        }

        // Overwrite chunk 0 (1->3 sectors) and chunk 2 (3->1 sectors).
        specs[0].seed = 0xCAFEBABEu; specs[0].len = 9500; specs[0].ts = 1700009001u;
        CHECK(st_region_write_chunk_nbt(region.get(), specs[0].lx, specs[0].lz,
              build_payload_chunk_nbt(specs[0].id, specs[0].seed, specs[0].len).get(), specs[0].ts));
        CHECK(st_region_chunk_sector_info(region.get(), specs[0].lx, specs[0].lz, &off, &cnt) && cnt == 3);

        specs[2].seed = 0xDEADBEEFu; specs[2].len = 200; specs[2].ts = 1700009002u;
        CHECK(st_region_write_chunk_nbt(region.get(), specs[2].lx, specs[2].lz,
              build_payload_chunk_nbt(specs[2].id, specs[2].seed, specs[2].len).get(), specs[2].ts));
        CHECK(st_region_chunk_sector_info(region.get(), specs[2].lx, specs[2].lz, &off, &cnt) && cnt == 1);

        // Delete 4 chunks to create free sector runs, then write new chunks and verify reuse.
        uint32_t freed_off1 = 0, freed_off4 = 0;
        uint8_t freed_cnt1 = 0, freed_cnt4 = 0;
        CHECK(st_region_chunk_sector_info(region.get(), specs[1].lx, specs[1].lz, &freed_off1, &freed_cnt1));
        CHECK(st_region_chunk_sector_info(region.get(), specs[4].lx, specs[4].lz, &freed_off4, &freed_cnt4));

        for (size_t idx : {size_t{1}, size_t{4}, size_t{5}, size_t{7}}) {
            specs[idx].alive = false;
            CHECK(st_region_delete_chunk(region.get(), specs[idx].lx, specs[idx].lz));
            CHECK(!st_region_has_chunk(region.get(), specs[idx].lx, specs[idx].lz));
            CHECK(st_region_chunk_timestamp(region.get(), specs[idx].lx, specs[idx].lz) == 0);
            CHECK(!st_region_chunk_sector_info(region.get(), specs[idx].lx, specs[idx].lz, &off, &cnt));
            CHECK(st_region_read_chunk_nbt(region.get(), specs[idx].lx, specs[idx].lz) == nullptr);
        }

        region.reset();
        const uintmax_t size_before_reuse = std::filesystem::file_size(mcr_path);
        const uint32_t max_sector_before = static_cast<uint32_t>(size_before_reuse / ST_REGION_SECTOR_BYTES);
        CHECK(size_before_reuse % ST_REGION_SECTOR_BYTES == 0);

        region = make_region(st_region_open(mcr_path.string().c_str(), false));
        CHECK(region != nullptr);
        if (!region) return;

        const SlotSpec newcomers[3] = {
            {29, 29, 501, 0x11223344u, 5400, 1700010001u, true},
            {30, 29, 502, 0x55667788u, 5400, 1700010002u, true},
            {29, 30, 503, 0xA1B2C3D4u, 220,  1700010003u, true},
        };
        bool hit_freed_hole = false;
        for (const SlotSpec& n : newcomers) {
            NbtPtr nbt = build_payload_chunk_nbt(n.id, n.seed, n.len);
            CHECK(st_region_write_chunk_nbt(region.get(), n.lx, n.lz, nbt.get(), n.ts));
            CHECK(st_region_chunk_sector_info(region.get(), n.lx, n.lz, &off, &cnt));
            CHECK(off >= 2 && static_cast<uint32_t>(off + cnt) <= max_sector_before);
            if (off == freed_off1 || off == freed_off4) hit_freed_hole = true;
            specs.push_back(n);
        }
        CHECK(hit_freed_hole);
        region.reset();
        CHECK(std::filesystem::file_size(mcr_path) == size_before_reuse);
        CHECK(std::filesystem::file_size(mcr_path) % ST_REGION_SECTOR_BYTES == 0);
    }

    CHECK(std::filesystem::file_size(mcr_path) % ST_REGION_SECTOR_BYTES == 0);

    RegionPtr reopened = make_region(st_region_open(mcr_path.string().c_str(), false));
    CHECK(reopened != nullptr);
    if (!reopened) return;
    for (const SlotSpec& s : specs) {
        if (s.alive) verify_payload_chunk(reopened.get(), s.lx, s.lz, s.id, s.seed, s.len, s.ts);
        else CHECK(!st_region_has_chunk(reopened.get(), s.lx, s.lz));
    }
}

void test_region_legacy_gzip_scheme1(const std::filesystem::path& tmp_dir) {
    const std::filesystem::path gz_mcr = tmp_dir / "test_gzip.mcr";
    std::error_code ec;
    std::filesystem::remove(gz_mcr, ec);
    {
        RegionPtr init = make_region(st_region_open(gz_mcr.string().c_str(), true));
        CHECK(init != nullptr);
    }

    NbtPtr nbt = make_nbt(st_nbt_new_compound());
    NbtPtr lvl = make_nbt(st_nbt_new_compound());
    st_nbt_compound_set(lvl.get(), "xPos", st_nbt_new_int(7));
    st_nbt_compound_set(lvl.get(), "zPos", st_nbt_new_int(-3));
    st_nbt_compound_set(lvl.get(), "LegacyMsg", st_nbt_new_string("Beta 1.7.3 Gzip"));
    st_nbt_compound_set(nbt.get(), "Level", lvl.release());

    size_t raw_size = 0, gz_size = 0;
    BytesPtr raw = make_bytes(st_nbt_write(nbt.get(), "", &raw_size));
    CHECK(raw != nullptr && raw_size > 0);
    BytesPtr gz = make_bytes(st_deflate_gzip(raw.get(), raw_size, 6, &gz_size));
    CHECK(gz != nullptr && gz_size > 0);
    if (!gz) return;

    const int lx = 5, lz = 9;
    const size_t slot_idx = static_cast<size_t>(lx + lz * ST_REGION_DIM);
    const uint32_t sector_off = 2;
    const uint8_t sector_cnt = static_cast<uint8_t>((5 + gz_size + ST_REGION_SECTOR_BYTES - 1) / ST_REGION_SECTOR_BYTES);
    const uint32_t ts = 1310000000u;

    std::FILE* f = std::fopen(gz_mcr.string().c_str(), "r+b");
    CHECK(f != nullptr);
    if (!f) return;
    uint8_t be4[4];
    write_be32(be4, (sector_off << 8) | sector_cnt);
    std::fseek(f, static_cast<long>(slot_idx * 4), SEEK_SET);
    std::fwrite(be4, 1, 4, f);
    write_be32(be4, ts);
    std::fseek(f, static_cast<long>(ST_REGION_SECTOR_BYTES + slot_idx * 4), SEEK_SET);
    std::fwrite(be4, 1, 4, f);

    std::vector<uint8_t> sec(static_cast<size_t>(sector_cnt) * ST_REGION_SECTOR_BYTES, 0);
    write_be32(sec.data(), static_cast<uint32_t>(gz_size + 1));
    sec[4] = static_cast<uint8_t>(ST_COMP_GZIP);
    std::memcpy(sec.data() + 5, gz.get(), gz_size);
    std::fseek(f, static_cast<long>(sector_off * ST_REGION_SECTOR_BYTES), SEEK_SET);
    std::fwrite(sec.data(), 1, sec.size(), f);
    std::fclose(f);

    RegionPtr region = make_region(st_region_open(gz_mcr.string().c_str(), false));
    CHECK(region != nullptr);
    if (!region) return;
    CHECK(st_region_has_chunk(region.get(), lx, lz));
    CHECK(st_region_chunk_timestamp(region.get(), lx, lz) == ts);
    NbtPtr loaded = make_nbt(st_region_read_chunk_nbt(region.get(), lx, lz));
    CHECK(loaded != nullptr);
    if (!loaded) return;
    const st_nbt* loaded_lvl = st_nbt_compound_get(loaded.get(), "Level");
    CHECK(loaded_lvl != nullptr);
    CHECK(st_nbt_get_int(st_nbt_compound_get(loaded_lvl, "xPos"), 0) == 7);
    CHECK(st_nbt_get_int(st_nbt_compound_get(loaded_lvl, "zPos"), 0) == -3);
    const char* msg = st_nbt_get_string(st_nbt_compound_get(loaded_lvl, "LegacyMsg"));
    CHECK(msg != nullptr && std::strcmp(msg, "Beta 1.7.3 Gzip") == 0);
}

st_level_data make_level_fixture(int v) {
    st_level_data l{};
    l.random_seed  = (v == 1) ? 3257840388504953787LL : -987654321012345LL;
    l.spawn_x = -12 + v * 5; l.spawn_y = 64 + v; l.spawn_z = 240 - v * 11;
    l.time = 14400LL * v; l.last_played = 1700000000000LL + v * 5000LL; l.size_on_disk = 4194304LL * v;
    std::snprintf(l.level_name, sizeof(l.level_name), "BetaWorld_%d", v);
    l.version = ST_MCREGION_VERSION;
    l.raining = (v % 2) == 1; l.rain_time = 12000 + v * 300;
    l.thundering = (v % 2) == 0; l.thunder_time = 6000 + v * 150;
    l.has_player = true;

    st_player_data& p = l.player;
    p.pos[0] = 12.5 + v; p.pos[1] = 71.62; p.pos[2] = -48.25 - v;
    p.motion[0] = 0.125 * v; p.motion[1] = -0.0784; p.motion[2] = -0.25;
    p.rotation[0] = 135.5f; p.rotation[1] = -12.25f;
    p.fall_distance = 1.5f * static_cast<float>(v);
    p.fire = static_cast<int16_t>(-20 + v); p.air = static_cast<int16_t>(300 - v * 10);
    p.on_ground = (v == 1); p.dimension = (v == 1) ? 0 : -1;
    p.health = static_cast<int16_t>(20 - v); p.hurt_time = static_cast<int16_t>(v);
    p.death_time = 0; p.attack_time = static_cast<int16_t>(v * 2);
    p.score = 1250 * v; p.sleeping = (v == 2); p.sleep_timer = static_cast<int16_t>(v * 15);
    p.inventory_count = ST_PLAYER_INVENTORY_MAX;
    for (int i = 0; i < 36; ++i) {
        p.inventory[i] = {static_cast<int16_t>(256 + i + v), static_cast<int16_t>(i * 3),
                          static_cast<int8_t>((i % 64) + 1), static_cast<int8_t>(i)};
    }
    for (int a = 0; a < 4; ++a) {
        p.inventory[36 + a] = {static_cast<int16_t>(310 + a + v), static_cast<int16_t>(10 + a * 5),
                               1, static_cast<int8_t>(100 + a)};
    }
    return l;
}

void check_level_equal(const st_level_data& a, const st_level_data& b) {
    CHECK(a.random_seed == b.random_seed && a.spawn_x == b.spawn_x && a.spawn_y == b.spawn_y && a.spawn_z == b.spawn_z);
    CHECK(a.time == b.time && a.last_played == b.last_played && a.size_on_disk == b.size_on_disk);
    CHECK(std::strcmp(a.level_name, b.level_name) == 0 && a.version == b.version && a.version == ST_MCREGION_VERSION);
    CHECK(a.raining == b.raining && a.rain_time == b.rain_time && a.thundering == b.thundering && a.thunder_time == b.thunder_time);
    CHECK(a.has_player && b.has_player);
    const st_player_data& pa = a.player, &pb = b.player;
    for (int i = 0; i < 3; ++i) CHECK(pa.pos[i] == pb.pos[i] && pa.motion[i] == pb.motion[i]);
    CHECK(pa.rotation[0] == pb.rotation[0] && pa.rotation[1] == pb.rotation[1] && pa.fall_distance == pb.fall_distance);
    CHECK(pa.fire == pb.fire && pa.air == pb.air && pa.on_ground == pb.on_ground && pa.dimension == pb.dimension);
    CHECK(pa.health == pb.health && pa.hurt_time == pb.hurt_time && pa.death_time == pb.death_time && pa.attack_time == pb.attack_time);
    CHECK(pa.score == pb.score && pa.sleeping == pb.sleeping && pa.sleep_timer == pb.sleep_timer);
    CHECK(pa.inventory_count == pb.inventory_count && pa.inventory_count == ST_PLAYER_INVENTORY_MAX);
    for (size_t i = 0; i < pa.inventory_count; ++i) {
        CHECK(pa.inventory[i].id == pb.inventory[i].id && pa.inventory[i].damage == pb.inventory[i].damage &&
              pa.inventory[i].count == pb.inventory[i].count && pa.inventory[i].slot == pb.inventory[i].slot);
    }
}

void test_level_save_and_rotation(const std::filesystem::path& tmp_dir) {
    const std::filesystem::path level_path = tmp_dir / "level.dat";
    const std::filesystem::path old_path   = tmp_dir / "level.dat_old";
    const std::filesystem::path new_path   = tmp_dir / "level.dat_new";
    std::error_code ec;
    std::filesystem::remove(level_path, ec);
    std::filesystem::remove(old_path, ec);
    std::filesystem::remove(new_path, ec);

    const st_level_data lvl1 = make_level_fixture(1);
    const st_level_data lvl2 = make_level_fixture(2);

    CHECK(st_level_save(level_path.string().c_str(), &lvl1));
    CHECK(std::filesystem::exists(level_path) && !std::filesystem::exists(old_path) && !std::filesystem::exists(new_path));
    st_level_data loaded{};
    CHECK(st_level_load(level_path.string().c_str(), &loaded));
    check_level_equal(lvl1, loaded);

    CHECK(st_level_save(level_path.string().c_str(), &lvl2));
    CHECK(std::filesystem::exists(level_path) && std::filesystem::exists(old_path) && !std::filesystem::exists(new_path));
    st_level_data loaded_old{}, loaded_cur{};
    CHECK(st_level_load(old_path.string().c_str(), &loaded_old));
    check_level_equal(lvl1, loaded_old);
    CHECK(st_level_load(level_path.string().c_str(), &loaded_cur));
    check_level_equal(lvl2, loaded_cur);
}

void set_nibble(uint8_t* arr, int x, int y, int z, uint8_t val) noexcept {
    const size_t bi = static_cast<size_t>((x * 16 + z) * 128 + y);
    arr[bi >> 1] = ((y & 1) == 0)
        ? static_cast<uint8_t>((arr[bi >> 1] & 0xF0u) | (val & 0x0Fu))
        : static_cast<uint8_t>((arr[bi >> 1] & 0x0Fu) | ((val & 0x0Fu) << 4));
}

uint8_t get_nibble(const uint8_t* arr, int x, int y, int z) noexcept {
    const size_t bi = static_cast<size_t>((x * 16 + z) * 128 + y);
    return ((y & 1) == 0) ? (arr[bi >> 1] & 0x0Fu) : ((arr[bi >> 1] >> 4) & 0x0Fu);
}

void test_chunk_nbt_roundtrip() {
    ChunkGuard src;
    src.data->x_pos = -12; src.data->z_pos = 34;
    src.data->last_update = 9876543210LL; src.data->terrain_populated = true;

    const size_t b0 = (0 * 16 + 0) * 128 + 0, b1 = (1 * 16 + 2) * 128 + 64;
    const size_t b2 = (15 * 16 + 15) * 128 + 127, b3 = (7 * 16 + 11) * 128 + 13;
    src.data->blocks[b0] = 7; src.data->blocks[b1] = 1; src.data->blocks[b2] = 57; src.data->blocks[b3] = 49;

    set_nibble(src.data->data, 3, 10, 5, 0x5);        set_nibble(src.data->data, 3, 11, 5, 0xC);
    set_nibble(src.data->sky_light, 3, 10, 5, 0xF);   set_nibble(src.data->sky_light, 3, 11, 5, 0x2);
    set_nibble(src.data->block_light, 3, 10, 5, 0x9); set_nibble(src.data->block_light, 3, 11, 5, 0xE);
    src.data->height_map[9 * 16 + 4] = 73; src.data->height_map[0 * 16 + 15] = 112;

    src.data->entities = st_nbt_new_list(ST_TAG_COMPOUND);
    for (const char* name : {"Pig", "Creeper"}) {
        st_nbt* e = st_nbt_new_compound();
        st_nbt_compound_set(e, "id", st_nbt_new_string(name));
        st_nbt_list_append(src.data->entities, e);
    }
    src.data->tile_entities = st_nbt_new_list(ST_TAG_COMPOUND);
    st_nbt* chest = st_nbt_new_compound();
    st_nbt_compound_set(chest, "id", st_nbt_new_string("Chest"));
    st_nbt_compound_set(chest, "x", st_nbt_new_int(-189));
    st_nbt_list_append(src.data->tile_entities, chest);

    NbtPtr nbt = make_nbt(st_chunk_to_nbt(src.data.get()));
    CHECK(nbt != nullptr);
    if (!nbt) return;
    const st_nbt* level = st_nbt_compound_get(nbt.get(), "Level");
    CHECK(level != nullptr);
    int32_t count = 0;
    const int8_t* raw_blocks = st_nbt_get_byte_array(st_nbt_compound_get(level, "Blocks"), &count);
    CHECK(raw_blocks != nullptr && count == ST_CHUNK_BLOCKS_SIZE);
    if (raw_blocks) {
        CHECK(static_cast<uint8_t>(raw_blocks[b0]) == 7 && static_cast<uint8_t>(raw_blocks[b1]) == 1 &&
              static_cast<uint8_t>(raw_blocks[b2]) == 57 && static_cast<uint8_t>(raw_blocks[b3]) == 49);
    }

    const size_t nib_idx = static_cast<size_t>((3 * 16 + 5) * 128 + 10) >> 1;
    const int8_t* raw_data  = st_nbt_get_byte_array(st_nbt_compound_get(level, "Data"), &count);
    const int8_t* raw_sky   = st_nbt_get_byte_array(st_nbt_compound_get(level, "SkyLight"), &count);
    const int8_t* raw_block = st_nbt_get_byte_array(st_nbt_compound_get(level, "BlockLight"), &count);
    const int8_t* raw_hm    = st_nbt_get_byte_array(st_nbt_compound_get(level, "HeightMap"), &count);
    CHECK(raw_data && static_cast<uint8_t>(raw_data[nib_idx]) == 0xC5u);
    CHECK(raw_sky && static_cast<uint8_t>(raw_sky[nib_idx]) == 0x2Fu);
    CHECK(raw_block && static_cast<uint8_t>(raw_block[nib_idx]) == 0xE9u);
    CHECK(raw_hm && static_cast<uint8_t>(raw_hm[9 * 16 + 4]) == 73 && static_cast<uint8_t>(raw_hm[0 * 16 + 15]) == 112);

    ChunkGuard out;
    CHECK(st_chunk_from_nbt(nbt.get(), out.data.get()));
    CHECK(out.data->x_pos == -12 && out.data->z_pos == 34);
    CHECK(out.data->last_update == 9876543210LL && out.data->terrain_populated);
    CHECK(std::memcmp(src.data->blocks, out.data->blocks, ST_CHUNK_BLOCKS_SIZE) == 0);
    CHECK(std::memcmp(src.data->data, out.data->data, ST_CHUNK_NIBBLE_SIZE) == 0);
    CHECK(std::memcmp(src.data->sky_light, out.data->sky_light, ST_CHUNK_NIBBLE_SIZE) == 0);
    CHECK(std::memcmp(src.data->block_light, out.data->block_light, ST_CHUNK_NIBBLE_SIZE) == 0);
    CHECK(std::memcmp(src.data->height_map, out.data->height_map, ST_CHUNK_HEIGHTMAP_SIZE) == 0);
    CHECK(get_nibble(out.data->data, 3, 10, 5) == 0x5 && get_nibble(out.data->data, 3, 11, 5) == 0xC);
    CHECK(get_nibble(out.data->sky_light, 3, 10, 5) == 0xF && get_nibble(out.data->sky_light, 3, 11, 5) == 0x2);
    CHECK(get_nibble(out.data->block_light, 3, 10, 5) == 0x9 && get_nibble(out.data->block_light, 3, 11, 5) == 0xE);

    CHECK(st_nbt_list_count(out.data->entities) == 2 && st_nbt_list_count(out.data->tile_entities) == 1);
    const char* e0 = st_nbt_get_string(st_nbt_compound_get(st_nbt_list_get(out.data->entities, 0), "id"));
    const char* e1 = st_nbt_get_string(st_nbt_compound_get(st_nbt_list_get(out.data->entities, 1), "id"));
    CHECK(e0 && std::strcmp(e0, "Pig") == 0 && e1 && std::strcmp(e1, "Creeper") == 0);

    st_nbt* extra = st_nbt_new_compound();
    st_nbt_compound_set(extra, "id", st_nbt_new_string("Sheep"));
    CHECK(st_nbt_list_append(out.data->entities, extra));
    CHECK(st_nbt_list_count(st_nbt_compound_get(level, "Entities")) == 2);

    st_chunk_destroy(out.data.get());
    CHECK(out.data->entities == nullptr && out.data->tile_entities == nullptr && out.data->x_pos == 0);
    st_chunk_destroy(nullptr);
}

} // namespace

int main() {
    const std::filesystem::path tmp_dir = get_test_tmp_dir();
    test_world_to_region();
    test_region_stress_and_reuse(tmp_dir);
    test_region_legacy_gzip_scheme1(tmp_dir);
    test_level_save_and_rotation(tmp_dir);
    test_chunk_nbt_roundtrip();

    if (g_failures != 0) {
        std::fprintf(stderr, "test_region_world FAILED with %d failure(s).\n", g_failures);
        return 1;
    }
    std::printf("test_region_world PASSED.\n");
    return 0;
}
