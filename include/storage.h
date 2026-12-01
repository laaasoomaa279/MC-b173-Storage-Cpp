#ifndef STORAGE_H
#define STORAGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
We made this header file to serve as a clean, isolated boundary between raw Beta 1.7.3 save files on disk and the rest of the modular engine
Everything inside src/ is written in C++20 from scratch — RFC 1951/1950/1952 DEFLATE, Zlib, and Gzip compression/decompression, Big-Endian NBT (strictly tags 0..10, Java Modified UTF-8), McRegion (.mcr) 4KiB sector allocation, and atomic level.dat / chunk serialization
Also... this file exposes a pure C11 ABI with zero dependencies (no zlib, no miniz, no STL containers like <vector> or <string>, no exceptions leaking across)
Storage does not know what block ID 1 is, how terrain is generated, or how physics works... it just reads and writes raw byte arrays, NBT trees, and sector-aligned regions faithfully so WorldGen, WorldSim, and Client can trust every single byte on disk

The prefix st_ stands for "Storage," acting as a uniform namespace to prevent symbol collisions...

We hope you find this file useful, whether in the context of this repository or for the game in general... Thank you
*/

enum {
    ST_CHUNK_WIDTH          = 16,
    ST_CHUNK_HEIGHT         = 128,
    ST_CHUNK_DEPTH          = 16,
    ST_CHUNK_BLOCKS_SIZE    = 32768, // 16 * 128 * 16 in XZY order: (x * 16 + z) * 128 + y
    ST_CHUNK_NIBBLE_SIZE    = 16384, // 4-bit nibbles (even y -> low 4 bits, odd y -> high 4 bits)
    ST_CHUNK_HEIGHTMAP_SIZE = 256,   // 16 * 16 in ZX order: z * 16 + x
    ST_REGION_DIM           = 32,    // 32x32 chunks per r.<rx>.<rz>.mcr
    ST_REGION_CHUNK_COUNT   = 1024,
    ST_REGION_SECTOR_BYTES  = 4096,
    ST_REGION_HEADER_BYTES  = 8192,  // 4KiB locations table + 4KiB timestamps table
    ST_REGION_MAX_SECTORS   = 255,   // Beta 1.7.3 hard cap (< 1 MiB per compressed chunk)
    ST_MCREGION_VERSION     = 19132, // level.dat "version" tag for Beta 1.3 .. Release 1.1
    ST_PLAYER_INVENTORY_MAX = 40     // 36 main/hotbar (0..35) + 4 armor (100..103)
};

typedef struct st_nbt    st_nbt;
typedef struct st_region st_region;

typedef enum st_compression {
    ST_COMP_GZIP = 1, // RFC 1952 (level.dat, player .dat, legacy chunk scheme 1)
    ST_COMP_ZLIB = 2  // RFC 1950 (standard McRegion chunk scheme 2)
} st_compression;

typedef enum st_nbt_type {
    ST_TAG_END        = 0,
    ST_TAG_BYTE       = 1,
    ST_TAG_SHORT      = 2,
    ST_TAG_INT        = 3,
    ST_TAG_LONG       = 4,
    ST_TAG_FLOAT      = 5,
    ST_TAG_DOUBLE     = 6,
    ST_TAG_BYTE_ARRAY = 7,
    ST_TAG_STRING     = 8,
    ST_TAG_LIST       = 9,
    ST_TAG_COMPOUND   = 10
} st_nbt_type;

typedef struct st_item_stack {
    int16_t id;
    int16_t damage;
    int8_t  count;
    int8_t  slot;
} st_item_stack;

typedef struct st_player_data {
    double        pos[3];
    double        motion[3];
    float         rotation[2];     // yaw, pitch
    float         fall_distance;
    int16_t       fire;
    int16_t       air;
    bool          on_ground;
    int32_t       dimension;       // 0 = Overworld, -1 = Nether
    int16_t       health;          // 0..20
    int16_t       hurt_time;
    int16_t       death_time;
    int16_t       attack_time;
    int32_t       score;
    bool          sleeping;
    int16_t       sleep_timer;
    st_item_stack inventory[ST_PLAYER_INVENTORY_MAX]; // 0..35 main/hotbar, 100..103 armor slots
    size_t        inventory_count;
} st_player_data;

typedef struct st_level_data {
    int64_t        random_seed;
    int32_t        spawn_x;
    int32_t        spawn_y;
    int32_t        spawn_z;
    int64_t        time;
    int64_t        last_played;
    int64_t        size_on_disk;
    char           level_name[256];
    int32_t        version;        // 19132 for McRegion
    bool           raining;
    int32_t        rain_time;
    bool           thundering;
    int32_t        thunder_time;
    bool           has_player;
    st_player_data player;
} st_level_data;

typedef struct st_chunk_data {
    int32_t x_pos;
    int32_t z_pos;
    int64_t last_update;
    bool    terrain_populated;
    uint8_t blocks[ST_CHUNK_BLOCKS_SIZE];        // XZY order: (x * 16 + z) * 128 + y
    uint8_t data[ST_CHUNK_NIBBLE_SIZE];          // 4-bit block metadata nibbles
    uint8_t sky_light[ST_CHUNK_NIBBLE_SIZE];     // 4-bit sky light nibbles
    uint8_t block_light[ST_CHUNK_NIBBLE_SIZE];   // 4-bit block light nibbles
    uint8_t height_map[ST_CHUNK_HEIGHTMAP_SIZE]; // ZX order: z * 16 + x
    st_nbt* entities;                            // owned TAG_List of TAG_Compound (may be NULL), freed by st_chunk_destroy()
    st_nbt* tile_entities;                       // owned TAG_List of TAG_Compound (may be NULL), freed by st_chunk_destroy()
} st_chunk_data;

const char* st_last_error(void); // <- borrowed thread-local string, valid until next error on this thread, do NOT free
void        st_release_bytes(void* data); // <- frees raw heap buffers returned by st_deflate_*, st_inflate_*, st_nbt_write, and out_root_name

uint32_t st_crc32(uint32_t crc, const uint8_t* data, size_t size); // <- IEEE 802.3 CRC-32 (pass 0 initially), pure computation
uint32_t st_adler32(uint32_t adler, const uint8_t* data, size_t size); // <- RFC 1950 Adler-32 (pass 1 initially), pure computation
uint8_t* st_deflate_zlib(const uint8_t* src, size_t src_size, int level, size_t* out_size); // <- returns owned Zlib stream, free with st_release_bytes()
uint8_t* st_inflate_zlib(const uint8_t* src, size_t src_size, size_t* out_size); // <- returns owned decompressed buffer (verifies Adler-32), free with st_release_bytes()
uint8_t* st_deflate_gzip(const uint8_t* src, size_t src_size, int level, size_t* out_size); // <- returns owned Gzip stream, free with st_release_bytes()
uint8_t* st_inflate_gzip(const uint8_t* src, size_t src_size, size_t* out_size); // <- returns owned decompressed buffer (verifies CRC-32 & ISIZE), free with st_release_bytes()

st_nbt*  st_nbt_read(const uint8_t* data, size_t size, char** out_root_name); // <- parses uncompressed Big-Endian NBT; returns owned tree (st_nbt_destroy) and optional owned root name (st_release_bytes)
uint8_t* st_nbt_write(const st_nbt* root, const char* root_name, size_t* out_size); // <- serializes NBT tree to uncompressed Big-Endian bytes; free with st_release_bytes()
st_nbt*  st_nbt_read_file(const char* file_path, char** out_root_name); // <- auto-detects Gzip (1F 8B), Zlib (78 ..), or raw (0A) NBT file; free with st_nbt_destroy()
bool     st_nbt_write_file(const char* file_path, const st_nbt* root, const char* root_name, st_compression comp); // <- writes compressed NBT file to disk
void     st_nbt_destroy(st_nbt* tag); // <- recursively destroys an NBT tag/tree and all owned children

st_nbt* st_nbt_new_compound(void); // <- returns owned empty TAG_Compound, destroy with st_nbt_destroy()
st_nbt* st_nbt_new_list(st_nbt_type elem_type); // <- returns owned empty TAG_List of elem_type, destroy with st_nbt_destroy()
st_nbt* st_nbt_new_byte(int8_t value); // <- returns owned TAG_Byte
st_nbt* st_nbt_new_short(int16_t value); // <- returns owned TAG_Short
st_nbt* st_nbt_new_int(int32_t value); // <- returns owned TAG_Int
st_nbt* st_nbt_new_long(int64_t value); // <- returns owned TAG_Long
st_nbt* st_nbt_new_float(float value); // <- returns owned TAG_Float
st_nbt* st_nbt_new_double(double value); // <- returns owned TAG_Double
st_nbt* st_nbt_new_byte_array(const int8_t* data, int32_t count); // <- copies count bytes into owned TAG_Byte_Array (count == 0 allowed with NULL data)
st_nbt* st_nbt_new_string(const char* utf8_str); // <- copies UTF-8 string into owned TAG_String (encoded as Java MUTF-8 on write)
st_nbt* st_nbt_clone(const st_nbt* tag); // <- deep-copies any NBT tag/subtree; destroy with st_nbt_destroy()

bool        st_nbt_compound_set(st_nbt* compound, const char* key, st_nbt* child); // <- transfers ownership of child to compound (replaces & frees existing key on collision)
st_nbt*     st_nbt_compound_get(const st_nbt* compound, const char* key); // <- borrowed pointer owned by compound, do NOT destroy
bool        st_nbt_compound_has(const st_nbt* compound, const char* key); // <- returns true if key exists in TAG_Compound
bool        st_nbt_compound_remove(st_nbt* compound, const char* key); // <- removes and destroys key from compound; returns false if absent
size_t      st_nbt_compound_count(const st_nbt* compound); // <- read-only query, returns 0 if NULL or not a compound
st_nbt*     st_nbt_compound_at(const st_nbt* compound, size_t index, const char** out_key); // <- borrowed child & key for iteration, valid until compound is mutated/destroyed

bool        st_nbt_list_append(st_nbt* list, st_nbt* item); // <- transfers ownership of item to list (rejects mismatched elem_type)
size_t      st_nbt_list_count(const st_nbt* list); // <- read-only query, returns 0 if NULL or not a list
st_nbt*     st_nbt_list_get(const st_nbt* list, size_t index); // <- borrowed pointer owned by list, do NOT destroy
st_nbt_type st_nbt_list_elem_type(const st_nbt* list); // <- returns element type of TAG_List, or ST_TAG_END if invalid/empty

st_nbt_type   st_nbt_type_of(const st_nbt* tag); // <- returns tag type, or ST_TAG_END if NULL
int8_t        st_nbt_get_byte(const st_nbt* tag, int8_t fallback); // <- safe typed read, returns fallback if NULL or wrong type
int16_t       st_nbt_get_short(const st_nbt* tag, int16_t fallback); // <- safe typed read
int32_t       st_nbt_get_int(const st_nbt* tag, int32_t fallback); // <- safe typed read
int64_t       st_nbt_get_long(const st_nbt* tag, int64_t fallback); // <- safe typed read
float         st_nbt_get_float(const st_nbt* tag, float fallback); // <- safe typed read
double        st_nbt_get_double(const st_nbt* tag, double fallback); // <- safe typed read
const char*   st_nbt_get_string(const st_nbt* tag); // <- borrowed UTF-8 string owned by tag, or NULL if wrong type, do NOT free
const int8_t* st_nbt_get_byte_array(const st_nbt* tag, int32_t* out_count); // <- borrowed byte array owned by tag, or NULL if wrong type, do NOT free
int8_t*       st_nbt_byte_array_mut(st_nbt* tag, int32_t* out_count); // <- mutable borrowed byte array owned by tag for in-place edits, do NOT free

st_region* st_region_open(const char* file_path, bool create_if_missing); // <- opens existing .mcr or creates valid 8192-byte region; close with st_region_close()
void       st_region_close(st_region* region); // <- flushes, ensures 4KiB file-size alignment, and closes handle
bool       st_region_has_chunk(const st_region* region, int local_x, int local_z); // <- local_x, local_z in [0..31]; read-only query
uint32_t   st_region_chunk_timestamp(const st_region* region, int local_x, int local_z); // <- returns epoch seconds from header, or 0 if absent
bool       st_region_chunk_sector_info(const st_region* region, int local_x, int local_z, uint32_t* out_sector_offset, uint8_t* out_sector_count); // <- inspects sector allocation in .mcr header
st_nbt*    st_region_read_chunk_nbt(st_region* region, int local_x, int local_z); // <- reads & decompresses (Gzip or Zlib) chunk NBT; free with st_nbt_destroy()
bool       st_region_write_chunk_nbt(st_region* region, int local_x, int local_z, const st_nbt* root, uint32_t timestamp_sec); // <- compresses with Zlib (scheme 2), reuses/allocates 4KiB sectors, updates header
bool       st_region_delete_chunk(st_region* region, int local_x, int local_z); // <- zeroes header slot and marks sectors free for reuse
void       st_world_to_region(int32_t chunk_x, int32_t chunk_z, int32_t* out_rx, int32_t* out_rz, int* out_local_x, int* out_local_z); // <- floor-divides negative coords properly (cx >> 5, cx & 31)

bool    st_level_load(const char* file_path, st_level_data* out_level); // <- decompresses Gzip level.dat and populates caller-provided st_level_data
bool    st_level_save(const char* file_path, const st_level_data* level); // <- writes level.dat atomically via level.dat_new -> level.dat_old -> level.dat
bool    st_chunk_from_nbt(const st_nbt* root, st_chunk_data* out_chunk); // <- extracts canonical b1.7.3 Level arrays and clones Entities/TileEntities; free with st_chunk_destroy()
st_nbt* st_chunk_to_nbt(const st_chunk_data* chunk); // <- builds canonical b1.7.3 chunk NBT tree ready for .mcr; free with st_nbt_destroy()
void    st_chunk_destroy(st_chunk_data* chunk); // <- frees owned entities/tile_entities NBT lists and zeroes struct

#ifdef __cplusplus
}
#endif

#endif // STORAGE_H