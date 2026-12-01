#include "internal.hpp"

#include <algorithm>
#include <filesystem>
#include <memory>
#include <new>
#include <system_error>

namespace {

using NbtPtr = std::unique_ptr<st_nbt, decltype(&st_nbt_destroy)>;

NbtPtr make_nbt_ptr(st_nbt* raw = nullptr) noexcept {
    return NbtPtr(raw, &st_nbt_destroy);
}

bool set_tag(st_nbt* compound, const char* key, st_nbt* child) noexcept {
    if (compound == nullptr || child == nullptr) {
        st_nbt_destroy(child);
        return false;
    }
    if (!st_nbt_compound_set(compound, key, child)) {
        st_nbt_destroy(child);
        return false;
    }
    return true;
}

bool append_tag(st_nbt* list, st_nbt* item) noexcept {
    if (list == nullptr || item == nullptr) {
        st_nbt_destroy(item);
        return false;
    }
    if (!st_nbt_list_append(list, item)) {
        st_nbt_destroy(item);
        return false;
    }
    return true;
}

void copy_cstr_bounded(char* dst, size_t dst_cap, const char* src, size_t src_max_len) noexcept {
    if (dst == nullptr || dst_cap == 0) return;
    if (src == nullptr) {
        dst[0] = '\0';
        return;
    }
    size_t len = 0;
    const size_t limit = std::min(dst_cap - 1, src_max_len);
    while (len < limit && src[len] != '\0') ++len;
    if (len > 0) std::memcpy(dst, src, len);
    dst[len] = '\0';
}

template <typename T, typename Getter>
void read_num_list(const st_nbt* compound, const char* key, T* dst, size_t count, Getter getter) noexcept {
    const st_nbt* list = st_nbt_compound_get(compound, key);
    if (st_nbt_type_of(list) != ST_TAG_LIST) return;
    const size_t n = std::min(count, st_nbt_list_count(list));
    for (size_t i = 0; i < n; ++i) {
        dst[i] = getter(st_nbt_list_get(list, i), T{0});
    }
}

template <typename T, typename Maker>
st_nbt* make_num_list(st_nbt_type elem_type, const T* values, size_t count, Maker maker) noexcept {
    NbtPtr list = make_nbt_ptr(st_nbt_new_list(elem_type));
    if (!list) return nullptr;
    for (size_t i = 0; i < count; ++i) {
        if (!append_tag(list.get(), maker(values[i]))) return nullptr;
    }
    return list.release();
}

void load_player_compound(const st_nbt* pt, st_player_data* out_player) noexcept {
    read_num_list(pt, "Pos", out_player->pos, 3, st_nbt_get_double);
    read_num_list(pt, "Motion", out_player->motion, 3, st_nbt_get_double);
    read_num_list(pt, "Rotation", out_player->rotation, 2, st_nbt_get_float);

    out_player->fall_distance = st_nbt_get_float(st_nbt_compound_get(pt, "fallDistance"), 0.0f);
    out_player->fire          = st_nbt_get_short(st_nbt_compound_get(pt, "Fire"), 0);
    out_player->air           = st_nbt_get_short(st_nbt_compound_get(pt, "Air"), 0);
    out_player->on_ground     = st_nbt_get_byte(st_nbt_compound_get(pt, "OnGround"), 0) != 0;
    out_player->dimension     = st_nbt_get_int(st_nbt_compound_get(pt, "Dimension"), 0);
    out_player->health        = st_nbt_get_short(st_nbt_compound_get(pt, "Health"), 0);
    out_player->hurt_time     = st_nbt_get_short(st_nbt_compound_get(pt, "HurtTime"), 0);
    out_player->death_time    = st_nbt_get_short(st_nbt_compound_get(pt, "DeathTime"), 0);
    out_player->attack_time   = st_nbt_get_short(st_nbt_compound_get(pt, "AttackTime"), 0);
    out_player->score         = st_nbt_get_int(st_nbt_compound_get(pt, "Score"), 0);
    out_player->sleeping      = st_nbt_get_byte(st_nbt_compound_get(pt, "Sleeping"), 0) != 0;
    out_player->sleep_timer   = st_nbt_get_short(st_nbt_compound_get(pt, "SleepTimer"), 0);

    const st_nbt* inv = st_nbt_compound_get(pt, "Inventory");
    if (st_nbt_type_of(inv) == ST_TAG_LIST) {
        const size_t total = st_nbt_list_count(inv);
        for (size_t i = 0; i < total && out_player->inventory_count < ST_PLAYER_INVENTORY_MAX; ++i) {
            const st_nbt* item = st_nbt_list_get(inv, i);
            if (st_nbt_type_of(item) != ST_TAG_COMPOUND) continue;
            st_item_stack& dst = out_player->inventory[out_player->inventory_count++];
            dst.id     = st_nbt_get_short(st_nbt_compound_get(item, "id"), 0);
            dst.damage = st_nbt_get_short(st_nbt_compound_get(item, "Damage"), 0);
            dst.count  = st_nbt_get_byte(st_nbt_compound_get(item, "Count"), 0);
            dst.slot   = st_nbt_get_byte(st_nbt_compound_get(item, "Slot"), 0);
        }
    }
}

st_nbt* build_player_compound(const st_player_data* p) noexcept {
    NbtPtr player = make_nbt_ptr(st_nbt_new_compound());
    if (!player) return nullptr;

    if (!set_tag(player.get(), "Pos", make_num_list(ST_TAG_DOUBLE, p->pos, 3, st_nbt_new_double)) ||
        !set_tag(player.get(), "Motion", make_num_list(ST_TAG_DOUBLE, p->motion, 3, st_nbt_new_double)) ||
        !set_tag(player.get(), "Rotation", make_num_list(ST_TAG_FLOAT, p->rotation, 2, st_nbt_new_float)) ||
        !set_tag(player.get(), "fallDistance", st_nbt_new_float(p->fall_distance)) ||
        !set_tag(player.get(), "Fire", st_nbt_new_short(p->fire)) ||
        !set_tag(player.get(), "Air", st_nbt_new_short(p->air)) ||
        !set_tag(player.get(), "OnGround", st_nbt_new_byte(p->on_ground ? 1 : 0)) ||
        !set_tag(player.get(), "Dimension", st_nbt_new_int(p->dimension)) ||
        !set_tag(player.get(), "Health", st_nbt_new_short(p->health)) ||
        !set_tag(player.get(), "HurtTime", st_nbt_new_short(p->hurt_time)) ||
        !set_tag(player.get(), "DeathTime", st_nbt_new_short(p->death_time)) ||
        !set_tag(player.get(), "AttackTime", st_nbt_new_short(p->attack_time)) ||
        !set_tag(player.get(), "Score", st_nbt_new_int(p->score)) ||
        !set_tag(player.get(), "Sleeping", st_nbt_new_byte(p->sleeping ? 1 : 0)) ||
        !set_tag(player.get(), "SleepTimer", st_nbt_new_short(p->sleep_timer))) {
        return nullptr;
    }

    NbtPtr inv = make_nbt_ptr(st_nbt_new_list(ST_TAG_COMPOUND));
    if (!inv) return nullptr;
    for (size_t i = 0; i < p->inventory_count; ++i) {
        const st_item_stack& src = p->inventory[i];
        NbtPtr item = make_nbt_ptr(st_nbt_new_compound());
        if (!item ||
            !set_tag(item.get(), "id", st_nbt_new_short(src.id)) ||
            !set_tag(item.get(), "Damage", st_nbt_new_short(src.damage)) ||
            !set_tag(item.get(), "Count", st_nbt_new_byte(src.count)) ||
            !set_tag(item.get(), "Slot", st_nbt_new_byte(src.slot)) ||
            !append_tag(inv.get(), item.release())) {
            return nullptr;
        }
    }
    if (!set_tag(player.get(), "Inventory", inv.release())) return nullptr;
    return player.release();
}

bool copy_chunk_byte_array(const st_nbt* compound, const char* key,
                           uint8_t* dst, int32_t expected_size) noexcept {
    const st_nbt* tag = st_nbt_compound_get(compound, key);
    int32_t count = 0;
    const int8_t* src = st_nbt_get_byte_array(tag, &count);
    if (src == nullptr || count != expected_size) {
        st_internal::set_error("st_chunk_from_nbt: '%s' missing or invalid size %d (expected %d)",
                               key, count, expected_size);
        return false;
    }
    std::memcpy(dst, src, static_cast<size_t>(expected_size));
    return true;
}

st_nbt* clone_or_empty_compound_list(const st_nbt* list, const char* field_name) noexcept {
    if (list == nullptr) return st_nbt_new_list(ST_TAG_COMPOUND);
    if (st_nbt_type_of(list) != ST_TAG_LIST) {
        st_internal::set_error("st_chunk_to_nbt: '%s' must be TAG_List", field_name);
        return nullptr;
    }
    return st_nbt_clone(list);
}

bool atomic_replace_file(const char* file_path, const st_nbt* root) {
    const std::string target_str(file_path);
    const std::filesystem::path target_path(target_str);
    const std::filesystem::path new_path(target_str + "_new");
    const std::filesystem::path old_path(target_str + "_old");

    if (!st_nbt_write_file(new_path.string().c_str(), root, "", ST_COMP_GZIP)) {
        std::error_code rm_ec;
        std::filesystem::remove(new_path, rm_ec);
        return false;
    }

    std::error_code ec;
    const bool target_exists = std::filesystem::exists(target_path, ec);
    if (ec) {
        std::error_code rm_ec;
        std::filesystem::remove(new_path, rm_ec);
        st_internal::set_error("st_level_save: failed checking target '%s'", file_path);
        return false;
    }

    if (target_exists) {
        std::filesystem::remove(old_path, ec);
        if (ec) {
            std::error_code rm_ec;
            std::filesystem::remove(new_path, rm_ec);
            st_internal::set_error("st_level_save: failed removing backup '%s_old'", file_path);
            return false;
        }
        std::filesystem::rename(target_path, old_path, ec);
        if (ec) {
            std::error_code rm_ec;
            std::filesystem::remove(new_path, rm_ec);
            st_internal::set_error("st_level_save: failed backing up '%s'", file_path);
            return false;
        }
    }

    std::filesystem::rename(new_path, target_path, ec);
    if (ec) {
        if (target_exists) {
            std::error_code rb_ec;
            std::filesystem::rename(old_path, target_path, rb_ec);
        }
        std::error_code rm_ec;
        std::filesystem::remove(new_path, rm_ec);
        st_internal::set_error("st_level_save: failed committing '%s'", file_path);
        return false;
    }
    return true;
}

} // namespace

extern "C" {

bool st_level_load(const char* file_path, st_level_data* out_level) {
    if (file_path == nullptr || file_path[0] == '\0' || out_level == nullptr) {
        st_internal::set_error("st_level_load: invalid arguments");
        return false;
    }
    std::memset(out_level, 0, sizeof(*out_level));

    try {
        NbtPtr root = make_nbt_ptr(st_nbt_read_file(file_path, nullptr));
        if (!root) return false;
        if (st_nbt_type_of(root.get()) != ST_TAG_COMPOUND) {
            st_internal::set_error("st_level_load: root tag is not TAG_Compound");
            return false;
        }
        const st_nbt* data = st_nbt_compound_get(root.get(), "Data");
        if (st_nbt_type_of(data) != ST_TAG_COMPOUND) {
            st_internal::set_error("st_level_load: missing or invalid 'Data' compound");
            return false;
        }

        out_level->random_seed  = st_nbt_get_long(st_nbt_compound_get(data, "RandomSeed"), 0);
        out_level->spawn_x      = st_nbt_get_int(st_nbt_compound_get(data, "SpawnX"), 0);
        out_level->spawn_y      = st_nbt_get_int(st_nbt_compound_get(data, "SpawnY"), 0);
        out_level->spawn_z      = st_nbt_get_int(st_nbt_compound_get(data, "SpawnZ"), 0);
        out_level->time         = st_nbt_get_long(st_nbt_compound_get(data, "Time"), 0);
        out_level->last_played  = st_nbt_get_long(st_nbt_compound_get(data, "LastPlayed"), 0);
        out_level->size_on_disk = st_nbt_get_long(st_nbt_compound_get(data, "SizeOnDisk"), 0);
        copy_cstr_bounded(out_level->level_name, sizeof(out_level->level_name),
                          st_nbt_get_string(st_nbt_compound_get(data, "LevelName")), 255);
        out_level->version      = st_nbt_get_int(st_nbt_compound_get(data, "version"), 0);
        out_level->raining      = st_nbt_get_byte(st_nbt_compound_get(data, "raining"), 0) != 0;
        out_level->rain_time    = st_nbt_get_int(st_nbt_compound_get(data, "rainTime"), 0);
        out_level->thundering   = st_nbt_get_byte(st_nbt_compound_get(data, "thundering"), 0) != 0;
        out_level->thunder_time = st_nbt_get_int(st_nbt_compound_get(data, "thunderTime"), 0);

        const st_nbt* player_tag = st_nbt_compound_get(data, "Player");
        if (st_nbt_type_of(player_tag) == ST_TAG_COMPOUND) {
            out_level->has_player = true;
            load_player_compound(player_tag, &out_level->player);
        }

        st_internal::clear_error();
        return true;
    } catch (const std::bad_alloc&) {
        std::memset(out_level, 0, sizeof(*out_level));
        st_internal::set_error("st_level_load: out of memory");
        return false;
    } catch (...) {
        std::memset(out_level, 0, sizeof(*out_level));
        st_internal::set_error("st_level_load: unexpected internal error");
        return false;
    }
}

bool st_level_save(const char* file_path, const st_level_data* level) {
    if (file_path == nullptr || file_path[0] == '\0' || level == nullptr) {
        st_internal::set_error("st_level_save: invalid arguments");
        return false;
    }
    if (level->has_player && level->player.inventory_count > ST_PLAYER_INVENTORY_MAX) {
        st_internal::set_error("st_level_save: inventory_count %llu exceeds max %d",
                               static_cast<unsigned long long>(level->player.inventory_count),
                               ST_PLAYER_INVENTORY_MAX);
        return false;
    }

    try {
        NbtPtr root = make_nbt_ptr(st_nbt_new_compound());
        NbtPtr data = make_nbt_ptr(st_nbt_new_compound());
        if (!root || !data) {
            st_internal::set_error("st_level_save: out of memory");
            return false;
        }

        char safe_name[256];
        copy_cstr_bounded(safe_name, sizeof(safe_name), level->level_name, 255);

        if (!set_tag(data.get(), "RandomSeed", st_nbt_new_long(level->random_seed)) ||
            !set_tag(data.get(), "SpawnX", st_nbt_new_int(level->spawn_x)) ||
            !set_tag(data.get(), "SpawnY", st_nbt_new_int(level->spawn_y)) ||
            !set_tag(data.get(), "SpawnZ", st_nbt_new_int(level->spawn_z)) ||
            !set_tag(data.get(), "Time", st_nbt_new_long(level->time)) ||
            !set_tag(data.get(), "LastPlayed", st_nbt_new_long(level->last_played)) ||
            !set_tag(data.get(), "SizeOnDisk", st_nbt_new_long(level->size_on_disk)) ||
            !set_tag(data.get(), "LevelName", st_nbt_new_string(safe_name)) ||
            !set_tag(data.get(), "version", st_nbt_new_int(level->version)) ||
            !set_tag(data.get(), "raining", st_nbt_new_byte(level->raining ? 1 : 0)) ||
            !set_tag(data.get(), "rainTime", st_nbt_new_int(level->rain_time)) ||
            !set_tag(data.get(), "thundering", st_nbt_new_byte(level->thundering ? 1 : 0)) ||
            !set_tag(data.get(), "thunderTime", st_nbt_new_int(level->thunder_time))) {
            st_internal::set_error("st_level_save: failed building Data compound");
            return false;
        }
        if (level->has_player &&
            !set_tag(data.get(), "Player", build_player_compound(&level->player))) {
            st_internal::set_error("st_level_save: failed building Player compound");
            return false;
        }
        if (!set_tag(root.get(), "Data", data.release())) {
            st_internal::set_error("st_level_save: failed attaching Data compound");
            return false;
        }

        if (!atomic_replace_file(file_path, root.get())) return false;
        st_internal::clear_error();
        return true;
    } catch (const std::bad_alloc&) {
        st_internal::set_error("st_level_save: out of memory");
        return false;
    } catch (...) {
        st_internal::set_error("st_level_save: unexpected internal error");
        return false;
    }
}

bool st_chunk_from_nbt(const st_nbt* root, st_chunk_data* out_chunk) {
    if (root == nullptr || out_chunk == nullptr) {
        st_internal::set_error("st_chunk_from_nbt: invalid arguments");
        return false;
    }
    std::memset(out_chunk, 0, sizeof(*out_chunk));

    try {
        if (st_nbt_type_of(root) != ST_TAG_COMPOUND) {
            st_internal::set_error("st_chunk_from_nbt: root tag is not TAG_Compound");
            return false;
        }
        const st_nbt* level = st_nbt_compound_get(root, "Level");
        if (st_nbt_type_of(level) != ST_TAG_COMPOUND) {
            st_internal::set_error("st_chunk_from_nbt: missing or invalid 'Level' compound");
            return false;
        }

        out_chunk->x_pos             = st_nbt_get_int(st_nbt_compound_get(level, "xPos"), 0);
        out_chunk->z_pos             = st_nbt_get_int(st_nbt_compound_get(level, "zPos"), 0);
        out_chunk->last_update       = st_nbt_get_long(st_nbt_compound_get(level, "LastUpdate"), 0);
        out_chunk->terrain_populated = st_nbt_get_byte(st_nbt_compound_get(level, "TerrainPopulated"), 0) != 0;

        if (!copy_chunk_byte_array(level, "Blocks", out_chunk->blocks, ST_CHUNK_BLOCKS_SIZE) ||
            !copy_chunk_byte_array(level, "Data", out_chunk->data, ST_CHUNK_NIBBLE_SIZE) ||
            !copy_chunk_byte_array(level, "SkyLight", out_chunk->sky_light, ST_CHUNK_NIBBLE_SIZE) ||
            !copy_chunk_byte_array(level, "BlockLight", out_chunk->block_light, ST_CHUNK_NIBBLE_SIZE) ||
            !copy_chunk_byte_array(level, "HeightMap", out_chunk->height_map, ST_CHUNK_HEIGHTMAP_SIZE)) {
            std::memset(out_chunk, 0, sizeof(*out_chunk));
            return false;
        }

        const st_nbt* entities = st_nbt_compound_get(level, "Entities");
        if (entities != nullptr && st_nbt_type_of(entities) == ST_TAG_LIST) {
            out_chunk->entities = st_nbt_clone(entities);
            if (out_chunk->entities == nullptr) {
                st_chunk_destroy(out_chunk);
                return false;
            }
        }
        const st_nbt* tile_entities = st_nbt_compound_get(level, "TileEntities");
        if (tile_entities != nullptr && st_nbt_type_of(tile_entities) == ST_TAG_LIST) {
            out_chunk->tile_entities = st_nbt_clone(tile_entities);
            if (out_chunk->tile_entities == nullptr) {
                st_chunk_destroy(out_chunk);
                return false;
            }
        }

        st_internal::clear_error();
        return true;
    } catch (const std::bad_alloc&) {
        st_chunk_destroy(out_chunk);
        st_internal::set_error("st_chunk_from_nbt: out of memory");
        return false;
    } catch (...) {
        st_chunk_destroy(out_chunk);
        st_internal::set_error("st_chunk_from_nbt: unexpected internal error");
        return false;
    }
}

st_nbt* st_chunk_to_nbt(const st_chunk_data* chunk) {
    if (chunk == nullptr) {
        st_internal::set_error("st_chunk_to_nbt: chunk is null");
        return nullptr;
    }

    try {
        NbtPtr root = make_nbt_ptr(st_nbt_new_compound());
        NbtPtr level = make_nbt_ptr(st_nbt_new_compound());
        if (!root || !level) {
            st_internal::set_error("st_chunk_to_nbt: out of memory");
            return nullptr;
        }

        if (!set_tag(level.get(), "xPos", st_nbt_new_int(chunk->x_pos)) ||
            !set_tag(level.get(), "zPos", st_nbt_new_int(chunk->z_pos)) ||
            !set_tag(level.get(), "LastUpdate", st_nbt_new_long(chunk->last_update)) ||
            !set_tag(level.get(), "TerrainPopulated", st_nbt_new_byte(chunk->terrain_populated ? 1 : 0)) ||
            !set_tag(level.get(), "Blocks",
                     st_nbt_new_byte_array(reinterpret_cast<const int8_t*>(chunk->blocks), ST_CHUNK_BLOCKS_SIZE)) ||
            !set_tag(level.get(), "Data",
                     st_nbt_new_byte_array(reinterpret_cast<const int8_t*>(chunk->data), ST_CHUNK_NIBBLE_SIZE)) ||
            !set_tag(level.get(), "SkyLight",
                     st_nbt_new_byte_array(reinterpret_cast<const int8_t*>(chunk->sky_light), ST_CHUNK_NIBBLE_SIZE)) ||
            !set_tag(level.get(), "BlockLight",
                     st_nbt_new_byte_array(reinterpret_cast<const int8_t*>(chunk->block_light), ST_CHUNK_NIBBLE_SIZE)) ||
            !set_tag(level.get(), "HeightMap",
                     st_nbt_new_byte_array(reinterpret_cast<const int8_t*>(chunk->height_map), ST_CHUNK_HEIGHTMAP_SIZE)) ||
            !set_tag(level.get(), "Entities", clone_or_empty_compound_list(chunk->entities, "Entities")) ||
            !set_tag(level.get(), "TileEntities", clone_or_empty_compound_list(chunk->tile_entities, "TileEntities")) ||
            !set_tag(root.get(), "Level", level.release())) {
            if (std::strcmp(st_last_error(), "") == 0) {
                st_internal::set_error("st_chunk_to_nbt: failed building Level NBT");
            }
            return nullptr;
        }

        st_internal::clear_error();
        return root.release();
    } catch (const std::bad_alloc&) {
        st_internal::set_error("st_chunk_to_nbt: out of memory");
        return nullptr;
    } catch (...) {
        st_internal::set_error("st_chunk_to_nbt: unexpected internal error");
        return nullptr;
    }
}

void st_chunk_destroy(st_chunk_data* chunk) {
    if (chunk == nullptr) return;
    st_nbt_destroy(chunk->entities);
    st_nbt_destroy(chunk->tile_entities);
    std::memset(chunk, 0, sizeof(*chunk));
}

} // extern "C"
