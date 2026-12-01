#include "storage.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ASSERT_TRUE(cond)                                                     \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            exit(1);                                                          \
        }                                                                     \
    } while (0)

#define ASSERT_ERR()                                                          \
    do {                                                                      \
        const char* err_msg__ = st_last_error();                              \
        ASSERT_TRUE(err_msg__ != NULL && err_msg__[0] != '\0');               \
    } while (0)

typedef void (*st_fn_ptr)(void);

typedef struct st_abi_table {
    const char*   (*last_error)(void);
    void          (*release_bytes)(void*);
    uint32_t      (*crc32)(uint32_t, const uint8_t*, size_t);
    uint32_t      (*adler32)(uint32_t, const uint8_t*, size_t);
    uint8_t*      (*deflate_zlib)(const uint8_t*, size_t, int, size_t*);
    uint8_t*      (*inflate_zlib)(const uint8_t*, size_t, size_t*);
    uint8_t*      (*deflate_gzip)(const uint8_t*, size_t, int, size_t*);
    uint8_t*      (*inflate_gzip)(const uint8_t*, size_t, size_t*);
    st_nbt*       (*nbt_read)(const uint8_t*, size_t, char**);
    uint8_t*      (*nbt_write)(const st_nbt*, const char*, size_t*);
    st_nbt*       (*nbt_read_file)(const char*, char**);
    bool          (*nbt_write_file)(const char*, const st_nbt*, const char*, st_compression);
    void          (*nbt_destroy)(st_nbt*);
    st_nbt*       (*nbt_new_compound)(void);
    st_nbt*       (*nbt_new_list)(st_nbt_type);
    st_nbt*       (*nbt_new_byte)(int8_t);
    st_nbt*       (*nbt_new_short)(int16_t);
    st_nbt*       (*nbt_new_int)(int32_t);
    st_nbt*       (*nbt_new_long)(int64_t);
    st_nbt*       (*nbt_new_float)(float);
    st_nbt*       (*nbt_new_double)(double);
    st_nbt*       (*nbt_new_byte_array)(const int8_t*, int32_t);
    st_nbt*       (*nbt_new_string)(const char*);
    st_nbt*       (*nbt_clone)(const st_nbt*);
    bool          (*nbt_compound_set)(st_nbt*, const char*, st_nbt*);
    st_nbt*       (*nbt_compound_get)(const st_nbt*, const char*);
    bool          (*nbt_compound_has)(const st_nbt*, const char*);
    bool          (*nbt_compound_remove)(st_nbt*, const char*);
    size_t        (*nbt_compound_count)(const st_nbt*);
    st_nbt*       (*nbt_compound_at)(const st_nbt*, size_t, const char**);
    bool          (*nbt_list_append)(st_nbt*, st_nbt*);
    size_t        (*nbt_list_count)(const st_nbt*);
    st_nbt*       (*nbt_list_get)(const st_nbt*, size_t);
    st_nbt_type   (*nbt_list_elem_type)(const st_nbt*);
    st_nbt_type   (*nbt_type_of)(const st_nbt*);
    int8_t        (*nbt_get_byte)(const st_nbt*, int8_t);
    int16_t       (*nbt_get_short)(const st_nbt*, int16_t);
    int32_t       (*nbt_get_int)(const st_nbt*, int32_t);
    int64_t       (*nbt_get_long)(const st_nbt*, int64_t);
    float         (*nbt_get_float)(const st_nbt*, float);
    double        (*nbt_get_double)(const st_nbt*, double);
    const char*   (*nbt_get_string)(const st_nbt*);
    const int8_t* (*nbt_get_byte_array)(const st_nbt*, int32_t*);
    int8_t*       (*nbt_byte_array_mut)(st_nbt*, int32_t*);
    st_region*    (*region_open)(const char*, bool);
    void          (*region_close)(st_region*);
    bool          (*region_has_chunk)(const st_region*, int, int);
    uint32_t      (*region_chunk_timestamp)(const st_region*, int, int);
    bool          (*region_chunk_sector_info)(const st_region*, int, int, uint32_t*, uint8_t*);
    st_nbt*       (*region_read_chunk_nbt)(st_region*, int, int);
    bool          (*region_write_chunk_nbt)(st_region*, int, int, const st_nbt*, uint32_t);
    bool          (*region_delete_chunk)(st_region*, int, int);
    void          (*world_to_region)(int32_t, int32_t, int32_t*, int32_t*, int*, int*);
    bool          (*level_load)(const char*, st_level_data*);
    bool          (*level_save)(const char*, const st_level_data*);
    bool          (*chunk_from_nbt)(const st_nbt*, st_chunk_data*);
    st_nbt*       (*chunk_to_nbt)(const st_chunk_data*);
    void          (*chunk_destroy)(st_chunk_data*);
} st_abi_table;

static void verify_abi_pointers(void) {
    static const st_abi_table tbl = {
        st_last_error, st_release_bytes, st_crc32, st_adler32,
        st_deflate_zlib, st_inflate_zlib, st_deflate_gzip, st_inflate_gzip,
        st_nbt_read, st_nbt_write, st_nbt_read_file, st_nbt_write_file, st_nbt_destroy,
        st_nbt_new_compound, st_nbt_new_list, st_nbt_new_byte, st_nbt_new_short,
        st_nbt_new_int, st_nbt_new_long, st_nbt_new_float, st_nbt_new_double,
        st_nbt_new_byte_array, st_nbt_new_string, st_nbt_clone,
        st_nbt_compound_set, st_nbt_compound_get, st_nbt_compound_has,
        st_nbt_compound_remove, st_nbt_compound_count, st_nbt_compound_at,
        st_nbt_list_append, st_nbt_list_count, st_nbt_list_get, st_nbt_list_elem_type,
        st_nbt_type_of, st_nbt_get_byte, st_nbt_get_short, st_nbt_get_int,
        st_nbt_get_long, st_nbt_get_float, st_nbt_get_double,
        st_nbt_get_string, st_nbt_get_byte_array, st_nbt_byte_array_mut,
        st_region_open, st_region_close, st_region_has_chunk,
        st_region_chunk_timestamp, st_region_chunk_sector_info,
        st_region_read_chunk_nbt, st_region_write_chunk_nbt,
        st_region_delete_chunk, st_world_to_region,
        st_level_load, st_level_save,
        st_chunk_from_nbt, st_chunk_to_nbt, st_chunk_destroy
    };
    const st_fn_ptr ptrs[] = {
        (st_fn_ptr)tbl.last_error, (st_fn_ptr)tbl.release_bytes,
        (st_fn_ptr)tbl.crc32, (st_fn_ptr)tbl.adler32,
        (st_fn_ptr)tbl.deflate_zlib, (st_fn_ptr)tbl.inflate_zlib,
        (st_fn_ptr)tbl.deflate_gzip, (st_fn_ptr)tbl.inflate_gzip,
        (st_fn_ptr)tbl.nbt_read, (st_fn_ptr)tbl.nbt_write,
        (st_fn_ptr)tbl.nbt_read_file, (st_fn_ptr)tbl.nbt_write_file, (st_fn_ptr)tbl.nbt_destroy,
        (st_fn_ptr)tbl.nbt_new_compound, (st_fn_ptr)tbl.nbt_new_list,
        (st_fn_ptr)tbl.nbt_new_byte, (st_fn_ptr)tbl.nbt_new_short,
        (st_fn_ptr)tbl.nbt_new_int, (st_fn_ptr)tbl.nbt_new_long,
        (st_fn_ptr)tbl.nbt_new_float, (st_fn_ptr)tbl.nbt_new_double,
        (st_fn_ptr)tbl.nbt_new_byte_array, (st_fn_ptr)tbl.nbt_new_string, (st_fn_ptr)tbl.nbt_clone,
        (st_fn_ptr)tbl.nbt_compound_set, (st_fn_ptr)tbl.nbt_compound_get,
        (st_fn_ptr)tbl.nbt_compound_has, (st_fn_ptr)tbl.nbt_compound_remove,
        (st_fn_ptr)tbl.nbt_compound_count, (st_fn_ptr)tbl.nbt_compound_at,
        (st_fn_ptr)tbl.nbt_list_append, (st_fn_ptr)tbl.nbt_list_count,
        (st_fn_ptr)tbl.nbt_list_get, (st_fn_ptr)tbl.nbt_list_elem_type,
        (st_fn_ptr)tbl.nbt_type_of, (st_fn_ptr)tbl.nbt_get_byte,
        (st_fn_ptr)tbl.nbt_get_short, (st_fn_ptr)tbl.nbt_get_int,
        (st_fn_ptr)tbl.nbt_get_long, (st_fn_ptr)tbl.nbt_get_float,
        (st_fn_ptr)tbl.nbt_get_double, (st_fn_ptr)tbl.nbt_get_string,
        (st_fn_ptr)tbl.nbt_get_byte_array, (st_fn_ptr)tbl.nbt_byte_array_mut,
        (st_fn_ptr)tbl.region_open, (st_fn_ptr)tbl.region_close,
        (st_fn_ptr)tbl.region_has_chunk, (st_fn_ptr)tbl.region_chunk_timestamp,
        (st_fn_ptr)tbl.region_chunk_sector_info, (st_fn_ptr)tbl.region_read_chunk_nbt,
        (st_fn_ptr)tbl.region_write_chunk_nbt, (st_fn_ptr)tbl.region_delete_chunk,
        (st_fn_ptr)tbl.world_to_region, (st_fn_ptr)tbl.level_load, (st_fn_ptr)tbl.level_save,
        (st_fn_ptr)tbl.chunk_from_nbt, (st_fn_ptr)tbl.chunk_to_nbt, (st_fn_ptr)tbl.chunk_destroy
    };
    _Static_assert(sizeof(ptrs) / sizeof(ptrs[0]) == 58, "Expected 58 public st_* functions");
    for (size_t i = 0; i < sizeof(ptrs) / sizeof(ptrs[0]); ++i) {
        ASSERT_TRUE(ptrs[i] != NULL);
    }
}

static void fuzz_compression_and_checksums(void) {
    const uint8_t empty[1] = {0};
    const uint8_t bad[2] = {0xFFu, 0x00u};
    size_t out_sz = 999u;

    st_release_bytes(NULL);
    ASSERT_TRUE(st_last_error() != NULL);
    ASSERT_TRUE(st_crc32(0u, NULL, 0u) == 0u);
    ASSERT_TRUE(st_crc32(123u, NULL, 8u) == 123u);
    ASSERT_TRUE(st_crc32(0u, empty, 0u) == 0u);
    ASSERT_TRUE(st_adler32(1u, NULL, 0u) == 1u);
    ASSERT_TRUE(st_adler32(456u, NULL, 8u) == 456u);
    ASSERT_TRUE(st_adler32(1u, empty, 0u) == 1u);

    ASSERT_TRUE(st_deflate_zlib(NULL, 4u, -1, &out_sz) == NULL && out_sz == 0u);
    ASSERT_ERR();
    uint8_t* empty_z = st_deflate_zlib(NULL, 0u, -1, &out_sz);
    ASSERT_TRUE(empty_z != NULL && out_sz > 0u);
    st_release_bytes(empty_z);

    ASSERT_TRUE(st_deflate_gzip(NULL, 4u, 99, &out_sz) == NULL && out_sz == 0u);
    ASSERT_ERR();
    uint8_t* empty_g = st_deflate_gzip(NULL, 0u, 99, &out_sz);
    ASSERT_TRUE(empty_g != NULL && out_sz > 0u);
    st_release_bytes(empty_g);

    ASSERT_TRUE(st_inflate_zlib(NULL, 0u, &out_sz) == NULL && out_sz == 0u);
    ASSERT_ERR();
    ASSERT_TRUE(st_inflate_zlib(empty, 0u, &out_sz) == NULL);
    ASSERT_ERR();
    ASSERT_TRUE(st_inflate_zlib(bad, sizeof(bad), NULL) == NULL);
    ASSERT_ERR();

    ASSERT_TRUE(st_inflate_gzip(NULL, 0u, &out_sz) == NULL && out_sz == 0u);
    ASSERT_ERR();
    ASSERT_TRUE(st_inflate_gzip(empty, 0u, &out_sz) == NULL);
    ASSERT_ERR();
    ASSERT_TRUE(st_inflate_gzip(bad, sizeof(bad), NULL) == NULL);
    ASSERT_ERR();
}

static void fuzz_nbt_and_containers(void) {
    const uint8_t bad_nbt[1] = {0};
    char* root_name = (char*)bad_nbt;
    size_t out_sz = 99u;
    int32_t arr_cnt = -1;
    const char* key_out = "sentinel";

    st_nbt_destroy(NULL);
    ASSERT_TRUE(st_nbt_read(NULL, 0u, &root_name) == NULL && root_name == NULL);
    ASSERT_ERR();
    ASSERT_TRUE(st_nbt_read(bad_nbt, 0u, NULL) == NULL);
    ASSERT_ERR();
    ASSERT_TRUE(st_nbt_read(bad_nbt, 1u, &root_name) == NULL && root_name == NULL);
    ASSERT_ERR();

    ASSERT_TRUE(st_nbt_read_file(NULL, &root_name) == NULL && root_name == NULL);
    ASSERT_ERR();
    ASSERT_TRUE(st_nbt_read_file("", &root_name) == NULL);
    ASSERT_ERR();
    ASSERT_TRUE(st_nbt_read_file("nonexistent_c_abi_test.nbt", &root_name) == NULL);
    ASSERT_ERR();

    ASSERT_TRUE(st_nbt_new_list((st_nbt_type)99) == NULL);
    ASSERT_ERR();
    ASSERT_TRUE(st_nbt_new_list((st_nbt_type)-1) == NULL);
    ASSERT_ERR();
    ASSERT_TRUE(st_nbt_new_byte_array(NULL, -1) == NULL);
    ASSERT_ERR();
    ASSERT_TRUE(st_nbt_new_string(NULL) == NULL);
    ASSERT_ERR();
    ASSERT_TRUE(st_nbt_clone(NULL) == NULL);
    ASSERT_ERR();

    st_nbt* arr0 = st_nbt_new_byte_array(NULL, 0);
    st_nbt* arr4 = st_nbt_new_byte_array(NULL, 4);
    ASSERT_TRUE(arr0 != NULL && arr4 != NULL);
    ASSERT_TRUE(st_nbt_get_byte_array(arr0, &arr_cnt) != NULL && arr_cnt == 0);
    ASSERT_TRUE(st_nbt_byte_array_mut(arr0, NULL) != NULL);
    const int8_t* p4 = st_nbt_get_byte_array(arr4, &arr_cnt);
    ASSERT_TRUE(p4 != NULL && arr_cnt == 4);
    for (int32_t i = 0; i < 4; ++i) ASSERT_TRUE(p4[i] == 0);
    int8_t* m4 = st_nbt_byte_array_mut(arr4, &arr_cnt);
    ASSERT_TRUE(m4 != NULL && arr_cnt == 4);

    st_nbt* comp = st_nbt_new_compound();
    st_nbt* list = st_nbt_new_list(ST_TAG_INT);
    st_nbt* b = st_nbt_new_byte(1);
    st_nbt* s = st_nbt_new_short(2);
    st_nbt* i = st_nbt_new_int(3);
    st_nbt* l = st_nbt_new_long(4);
    st_nbt* f = st_nbt_new_float(1.5f);
    st_nbt* d = st_nbt_new_double(2.5);
    st_nbt* str = st_nbt_new_string("");
    ASSERT_TRUE(comp && list && b && s && i && l && f && d && str);

    ASSERT_TRUE(st_nbt_write(NULL, NULL, &out_sz) == NULL && out_sz == 0u);
    ASSERT_ERR();
    ASSERT_TRUE(st_nbt_write(b, "x", &out_sz) == NULL && out_sz == 0u);
    ASSERT_ERR();
    ASSERT_TRUE(!st_nbt_write_file(NULL, comp, NULL, ST_COMP_ZLIB));
    ASSERT_ERR();
    ASSERT_TRUE(!st_nbt_write_file("", comp, NULL, ST_COMP_GZIP));
    ASSERT_ERR();
    ASSERT_TRUE(!st_nbt_write_file("unused_c_abi.nbt", comp, NULL, (st_compression)99));
    ASSERT_ERR();

    ASSERT_TRUE(!st_nbt_compound_set(NULL, "k", b));
    ASSERT_ERR();
    ASSERT_TRUE(!st_nbt_compound_set(comp, NULL, b));
    ASSERT_ERR();
    ASSERT_TRUE(!st_nbt_compound_set(comp, "k", NULL));
    ASSERT_ERR();
    ASSERT_TRUE(!st_nbt_compound_set(comp, "self", comp));
    ASSERT_ERR();
    ASSERT_TRUE(st_nbt_compound_get(NULL, "k") == NULL);
    ASSERT_TRUE(st_nbt_compound_get(b, "k") == NULL);
    ASSERT_TRUE(!st_nbt_compound_has(NULL, "k"));
    ASSERT_TRUE(!st_nbt_compound_has(comp, NULL));
    ASSERT_TRUE(!st_nbt_compound_remove(NULL, "k"));
    ASSERT_TRUE(!st_nbt_compound_remove(b, "k"));
    ASSERT_TRUE(st_nbt_compound_count(NULL) == 0u);
    ASSERT_TRUE(st_nbt_compound_count(b) == 0u);
    ASSERT_TRUE(st_nbt_compound_at(NULL, 0u, &key_out) == NULL && key_out == NULL);
    ASSERT_TRUE(st_nbt_compound_at(comp, 99u, &key_out) == NULL && key_out == NULL);

    ASSERT_TRUE(!st_nbt_list_append(NULL, i));
    ASSERT_ERR();
    ASSERT_TRUE(!st_nbt_list_append(list, list));
    ASSERT_ERR();
    ASSERT_TRUE(!st_nbt_list_append(list, b));
    ASSERT_ERR();
    ASSERT_TRUE(st_nbt_list_count(NULL) == 0u && st_nbt_list_count(comp) == 0u);
    ASSERT_TRUE(st_nbt_list_get(NULL, 0u) == NULL && st_nbt_list_get(list, 99u) == NULL);
    ASSERT_TRUE(st_nbt_list_elem_type(NULL) == ST_TAG_END);
    ASSERT_TRUE(st_nbt_list_elem_type(comp) == ST_TAG_END);

    ASSERT_TRUE(st_nbt_type_of(NULL) == ST_TAG_END);
    ASSERT_TRUE(st_nbt_get_byte(NULL, -7) == -7 && st_nbt_get_byte(comp, -7) == -7);
    ASSERT_TRUE(st_nbt_get_short(NULL, -8) == -8 && st_nbt_get_short(comp, -8) == -8);
    ASSERT_TRUE(st_nbt_get_int(NULL, -9) == -9 && st_nbt_get_int(comp, -9) == -9);
    ASSERT_TRUE(st_nbt_get_long(NULL, -10) == -10 && st_nbt_get_long(comp, -10) == -10);
    ASSERT_TRUE(st_nbt_get_float(NULL, 3.25f) == 3.25f && st_nbt_get_float(comp, 3.25f) == 3.25f);
    ASSERT_TRUE(st_nbt_get_double(NULL, 4.5) == 4.5 && st_nbt_get_double(comp, 4.5) == 4.5);
    ASSERT_TRUE(st_nbt_get_string(NULL) == NULL && st_nbt_get_string(comp) == NULL);
    ASSERT_TRUE(st_nbt_get_byte_array(NULL, &arr_cnt) == NULL && arr_cnt == 0);
    ASSERT_TRUE(st_nbt_byte_array_mut(NULL, &arr_cnt) == NULL && arr_cnt == 0);

    st_nbt_destroy(arr0);
    st_nbt_destroy(arr4);
    st_nbt_destroy(comp);
    st_nbt_destroy(list);
    st_nbt_destroy(b);
    st_nbt_destroy(s);
    st_nbt_destroy(i);
    st_nbt_destroy(l);
    st_nbt_destroy(f);
    st_nbt_destroy(d);
    st_nbt_destroy(str);
}

static void fuzz_region_and_schema(void) {
    uint32_t sec_off = 99u;
    uint8_t sec_cnt = 99u;
    int32_t rx = 0, rz = 0;
    int lx = 0, lz = 0;
    st_level_data lvl;
    st_chunk_data chunk;
    st_nbt* comp = st_nbt_new_compound();
    ASSERT_TRUE(comp != NULL);

    st_region_close(NULL);
    st_chunk_destroy(NULL);
    memset(&lvl, 0, sizeof(lvl));
    memset(&chunk, 0, sizeof(chunk));

    ASSERT_TRUE(st_region_open(NULL, false) == NULL);
    ASSERT_ERR();
    ASSERT_TRUE(st_region_open("", false) == NULL);
    ASSERT_ERR();
    ASSERT_TRUE(st_region_open("nonexistent_dir_c_abi/r.0.0.mcr", false) == NULL);
    ASSERT_ERR();

    ASSERT_TRUE(!st_region_has_chunk(NULL, -1, 32));
    ASSERT_TRUE(st_region_chunk_timestamp(NULL, -1, 32) == 0u);
    ASSERT_TRUE(!st_region_chunk_sector_info(NULL, -1, 32, &sec_off, &sec_cnt));
    ASSERT_TRUE(sec_off == 0u && sec_cnt == 0u);
    ASSERT_TRUE(st_region_read_chunk_nbt(NULL, -1, 32) == NULL);
    ASSERT_ERR();
    ASSERT_TRUE(!st_region_write_chunk_nbt(NULL, -1, 32, comp, 1u));
    ASSERT_ERR();
    ASSERT_TRUE(!st_region_delete_chunk(NULL, 32, -1));
    ASSERT_ERR();

    st_world_to_region(-1, -33, NULL, NULL, NULL, NULL);
    st_world_to_region(-1, -33, &rx, &rz, &lx, &lz);
    ASSERT_TRUE(rx == -1 && rz == -2 && lx == 31 && lz == 31);

    ASSERT_TRUE(!st_level_load(NULL, NULL));
    ASSERT_ERR();
    ASSERT_TRUE(!st_level_load("nonexistent_c_abi_level.dat", &lvl));
    ASSERT_ERR();

    ASSERT_TRUE(!st_level_save(NULL, NULL));
    ASSERT_ERR();
    lvl.has_player = true;
    lvl.player.inventory_count = ST_PLAYER_INVENTORY_MAX + 1u;
    ASSERT_TRUE(!st_level_save("unused_c_abi_level.dat", &lvl));
    ASSERT_ERR();

    ASSERT_TRUE(!st_chunk_from_nbt(NULL, NULL));
    ASSERT_ERR();
    ASSERT_TRUE(!st_chunk_from_nbt(comp, &chunk));
    ASSERT_ERR();
    ASSERT_TRUE(st_chunk_to_nbt(NULL) == NULL);
    ASSERT_ERR();

    st_chunk_destroy(&chunk);
    st_nbt_destroy(comp);
}

int main(void) {
    verify_abi_pointers();
    fuzz_compression_and_checksums();
    fuzz_nbt_and_containers();
    fuzz_region_and_schema();
    printf("test_c_abi: PASS (58 ABI symbols + negative fuzzing)\n");
    return 0;
}
