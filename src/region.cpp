#include "internal.hpp"

#include <limits>
#include <memory>
#include <new>

namespace {

bool valid_local_coords(int local_x, int local_z) noexcept {
    return local_x >= 0 && local_x < ST_REGION_DIM && local_z >= 0 && local_z < ST_REGION_DIM;
}

size_t chunk_slot_index(int local_x, int local_z) noexcept {
    return static_cast<size_t>(local_x + local_z * ST_REGION_DIM);
}

bool read_exact(std::FILE* f, uint8_t* dst, size_t len) noexcept {
    return len == 0 || std::fread(dst, 1, len, f) == len;
}

bool write_exact(std::FILE* f, const uint8_t* src, size_t len) noexcept {
    return len == 0 || std::fwrite(src, 1, len, f) == len;
}

bool write_zero_bytes(std::FILE* f, uint64_t count) noexcept {
    const uint8_t zeros[ST_REGION_SECTOR_BYTES]{};
    while (count > 0) {
        const size_t chunk = (count > ST_REGION_SECTOR_BYTES)
                                 ? static_cast<size_t>(ST_REGION_SECTOR_BYTES)
                                 : static_cast<size_t>(count);
        if (!write_exact(f, zeros, chunk)) return false;
        count -= chunk;
    }
    return true;
}

bool get_file_size(std::FILE* f, int64_t* out_size) noexcept {
    if (!st_internal::file_seek(f, 0, SEEK_END)) return false;
    const int64_t sz = st_internal::file_tell(f);
    if (sz < 0) return false;
    *out_size = sz;
    return true;
}

bool pad_file_to_sector_boundary(std::FILE* f, int64_t current_size, int64_t* out_aligned_size) noexcept {
    if (current_size < 0) return false;
    const uint64_t cur = static_cast<uint64_t>(current_size);
    uint64_t target = cur;
    if (cur < ST_REGION_HEADER_BYTES) {
        target = ST_REGION_HEADER_BYTES;
    } else if (const uint64_t rem = cur % ST_REGION_SECTOR_BYTES; rem != 0) {
        const uint64_t add = ST_REGION_SECTOR_BYTES - rem;
        if (cur > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) - add) return false;
        target = cur + add;
    }

    if (target > cur) {
        if (!st_internal::file_seek(f, current_size, SEEK_SET) ||
            !write_zero_bytes(f, target - cur) ||
            std::fflush(f) != 0) {
            return false;
        }
    }
    if (out_aligned_size != nullptr) *out_aligned_size = static_cast<int64_t>(target);
    return true;
}

bool write_slot_header(std::FILE* f, size_t idx, uint32_t loc, uint32_t timestamp_sec) noexcept {
    uint8_t buf[4];
    st_internal::write_be32(buf, loc);
    if (!st_internal::file_seek(f, static_cast<int64_t>(idx) * 4, SEEK_SET) ||
        !write_exact(f, buf, 4)) {
        return false;
    }
    st_internal::write_be32(buf, timestamp_sec);
    const int64_t ts_off = static_cast<int64_t>(ST_REGION_SECTOR_BYTES) + static_cast<int64_t>(idx) * 4;
    return st_internal::file_seek(f, ts_off, SEEK_SET) &&
           write_exact(f, buf, 4) &&
           std::fflush(f) == 0;
}

void mark_sectors(std::vector<uint8_t>& map, uint32_t off, uint32_t cnt, uint8_t val) noexcept {
    if (off < 2 || cnt == 0) return;
    if (static_cast<uint64_t>(off) + cnt > map.size()) return;
    for (uint32_t i = 0; i < cnt; ++i) {
        map[static_cast<size_t>(off) + i] = val;
    }
}

bool find_or_extend_sectors(std::vector<uint8_t>& cand, uint8_t sectors_needed, uint32_t* out_offset) {
    if (cand.size() < 2) return false;

    size_t run_start = 2;
    size_t run_len = 0;
    for (size_t s = 2; s < cand.size(); ++s) {
        if (cand[s] == 0) {
            if (run_len == 0) run_start = s;
            if (++run_len == sectors_needed) {
                if (run_start > 0xFFFFFFu) return false;
                *out_offset = static_cast<uint32_t>(run_start);
                return true;
            }
        } else {
            run_len = 0;
        }
    }

    size_t trailing_free = 0;
    for (size_t s = cand.size(); s > 2 && cand[s - 1] == 0; --s) {
        ++trailing_free;
    }
    const size_t alloc_start = cand.size() - trailing_free;
    if (alloc_start > 0xFFFFFFu) return false;

    const size_t extra = static_cast<size_t>(sectors_needed) - trailing_free;
    cand.insert(cand.end(), extra, 0);
    *out_offset = static_cast<uint32_t>(alloc_start);
    return true;
}

} // namespace

extern "C" {

void st_world_to_region(int32_t chunk_x, int32_t chunk_z,
                        int32_t* out_rx, int32_t* out_rz,
                        int* out_local_x, int* out_local_z) {
    if (out_rx != nullptr) *out_rx = chunk_x >> 5;
    if (out_rz != nullptr) *out_rz = chunk_z >> 5;
    if (out_local_x != nullptr) *out_local_x = static_cast<int>(chunk_x & 31);
    if (out_local_z != nullptr) *out_local_z = static_cast<int>(chunk_z & 31);
}

st_region* st_region_open(const char* file_path, bool create_if_missing) {
    if (file_path == nullptr || file_path[0] == '\0') {
        st_internal::set_error("st_region_open: file_path is null or empty");
        return nullptr;
    }

    try {
        std::FILE* f = std::fopen(file_path, "r+b");
        if (f == nullptr) {
            if (!create_if_missing) {
                st_internal::set_error("st_region_open: cannot open region file '%s'", file_path);
                return nullptr;
            }
            f = std::fopen(file_path, "w+b");
            if (f == nullptr) {
                st_internal::set_error("st_region_open: cannot create region file '%s'", file_path);
                return nullptr;
            }
            if (!write_zero_bytes(f, ST_REGION_HEADER_BYTES) || std::fflush(f) != 0) {
                std::fclose(f);
                st_internal::set_error("st_region_open: failed to initialize header in '%s'", file_path);
                return nullptr;
            }
        }

        std::unique_ptr<st_region> region(new (std::nothrow) st_region());
        if (!region) {
            std::fclose(f);
            st_internal::set_error("st_region_open: out of memory");
            return nullptr;
        }
        region->file = f;

        int64_t raw_size = 0;
        int64_t aligned_size = 0;
        if (!get_file_size(f, &raw_size) || !pad_file_to_sector_boundary(f, raw_size, &aligned_size)) {
            st_internal::set_error("st_region_open: failed to inspect or align '%s'", file_path);
            return nullptr;
        }

        uint8_t header[ST_REGION_HEADER_BYTES];
        if (!st_internal::file_seek(f, 0, SEEK_SET) || !read_exact(f, header, ST_REGION_HEADER_BYTES)) {
            st_internal::set_error("st_region_open: failed to read header from '%s'", file_path);
            return nullptr;
        }

        const uint64_t total_sectors_u64 = static_cast<uint64_t>(aligned_size) / ST_REGION_SECTOR_BYTES;
        if (total_sectors_u64 < 2 || total_sectors_u64 > std::numeric_limits<size_t>::max()) {
            st_internal::set_error("st_region_open: invalid sector count %llu in '%s'",
                                   static_cast<unsigned long long>(total_sectors_u64), file_path);
            return nullptr;
        }

        region->sector_used.assign(static_cast<size_t>(total_sectors_u64), 0);
        region->sector_used[0] = 1;
        region->sector_used[1] = 1;

        for (size_t i = 0; i < ST_REGION_CHUNK_COUNT; ++i) {
            const uint32_t loc = st_internal::read_be32(header + i * 4);
            const uint32_t ts  = st_internal::read_be32(header + ST_REGION_SECTOR_BYTES + i * 4);
            region->locations[i]  = loc;
            region->timestamps[i] = ts;
            if (loc != 0) {
                mark_sectors(region->sector_used, loc >> 8, loc & 0xFFu, 1);
            }
        }

        st_internal::clear_error();
        return region.release();
    } catch (const std::bad_alloc&) {
        st_internal::set_error("st_region_open: out of memory");
        return nullptr;
    } catch (...) {
        st_internal::set_error("st_region_open: unexpected internal error");
        return nullptr;
    }
}

void st_region_close(st_region* region) {
    if (region == nullptr) return;
    if (region->file != nullptr) {
        std::fflush(region->file);
        int64_t sz = 0;
        if (get_file_size(region->file, &sz)) {
            pad_file_to_sector_boundary(region->file, sz, nullptr);
        }
        std::fflush(region->file);
    }
    delete region;
}

bool st_region_has_chunk(const st_region* region, int local_x, int local_z) {
    if (region == nullptr || !valid_local_coords(local_x, local_z)) return false;
    return region->locations[chunk_slot_index(local_x, local_z)] != 0;
}

uint32_t st_region_chunk_timestamp(const st_region* region, int local_x, int local_z) {
    if (region == nullptr || !valid_local_coords(local_x, local_z)) return 0;
    const size_t idx = chunk_slot_index(local_x, local_z);
    return (region->locations[idx] == 0) ? 0u : region->timestamps[idx];
}

bool st_region_chunk_sector_info(const st_region* region, int local_x, int local_z,
                                 uint32_t* out_sector_offset, uint8_t* out_sector_count) {
    if (out_sector_offset != nullptr) *out_sector_offset = 0;
    if (out_sector_count != nullptr) *out_sector_count = 0;
    if (region == nullptr || !valid_local_coords(local_x, local_z)) return false;

    const uint32_t loc = region->locations[chunk_slot_index(local_x, local_z)];
    if (loc == 0) return false;
    if (out_sector_offset != nullptr) *out_sector_offset = loc >> 8;
    if (out_sector_count != nullptr) *out_sector_count = static_cast<uint8_t>(loc & 0xFFu);
    return true;
}

st_nbt* st_region_read_chunk_nbt(st_region* region, int local_x, int local_z) {
    if (region == nullptr || region->file == nullptr || !valid_local_coords(local_x, local_z)) {
        st_internal::set_error("st_region_read_chunk_nbt: invalid region or coordinates (%d, %d)",
                               local_x, local_z);
        return nullptr;
    }

    try {
        const uint32_t loc = region->locations[chunk_slot_index(local_x, local_z)];
        if (loc == 0) {
            st_internal::set_error("Chunk not present (%d, %d)", local_x, local_z);
            return nullptr;
        }

        const uint32_t off = loc >> 8;
        const uint32_t cnt = loc & 0xFFu;
        if (off < 2 || cnt == 0) {
            st_internal::set_error("st_region_read_chunk_nbt: corrupt header entry (off=%u, cnt=%u)", off, cnt);
            return nullptr;
        }

        int64_t file_size = 0;
        if (!get_file_size(region->file, &file_size)) {
            st_internal::set_error("st_region_read_chunk_nbt: failed to determine file size");
            return nullptr;
        }
        const uint64_t end_byte = (static_cast<uint64_t>(off) + cnt) * ST_REGION_SECTOR_BYTES;
        if (end_byte > static_cast<uint64_t>(file_size)) {
            st_internal::set_error("st_region_read_chunk_nbt: chunk sectors exceed file size");
            return nullptr;
        }

        uint8_t hdr[5];
        const int64_t chunk_offset = static_cast<int64_t>(off) * ST_REGION_SECTOR_BYTES;
        if (!st_internal::file_seek(region->file, chunk_offset, SEEK_SET) ||
            !read_exact(region->file, hdr, sizeof(hdr))) {
            st_internal::set_error("st_region_read_chunk_nbt: failed to read chunk header");
            return nullptr;
        }

        const uint32_t len = st_internal::read_be32(hdr);
        const uint8_t scheme = hdr[4];
        const uint64_t max_bytes = static_cast<uint64_t>(cnt) * ST_REGION_SECTOR_BYTES;
        if (len < 1 || static_cast<uint64_t>(len) + 4 > max_bytes) {
            st_internal::set_error("st_region_read_chunk_nbt: invalid chunk payload length %u", len);
            return nullptr;
        }

        const size_t payload_size = static_cast<size_t>(len - 1);
        std::vector<uint8_t> compressed(payload_size);
        if (!read_exact(region->file, compressed.data(), payload_size)) {
            st_internal::set_error("st_region_read_chunk_nbt: failed to read chunk payload");
            return nullptr;
        }

        size_t raw_size = 0;
        uint8_t* raw_ptr = nullptr;
        if (scheme == ST_COMP_GZIP) {
            raw_ptr = st_inflate_gzip(compressed.data(), payload_size, &raw_size);
        } else if (scheme == ST_COMP_ZLIB) {
            raw_ptr = st_inflate_zlib(compressed.data(), payload_size, &raw_size);
        } else {
            st_internal::set_error("st_region_read_chunk_nbt: unsupported compression scheme %u",
                                   static_cast<unsigned>(scheme));
            return nullptr;
        }
        if (raw_ptr == nullptr) return nullptr;

        std::unique_ptr<uint8_t, decltype(&st_release_bytes)> raw_guard(raw_ptr, &st_release_bytes);
        return st_nbt_read(raw_guard.get(), raw_size, nullptr);
    } catch (const std::bad_alloc&) {
        st_internal::set_error("st_region_read_chunk_nbt: out of memory");
        return nullptr;
    } catch (...) {
        st_internal::set_error("st_region_read_chunk_nbt: unexpected internal error");
        return nullptr;
    }
}

bool st_region_write_chunk_nbt(st_region* region, int local_x, int local_z,
                               const st_nbt* root, uint32_t timestamp_sec) {
    if (region == nullptr || region->file == nullptr ||
        !valid_local_coords(local_x, local_z) || root == nullptr) {
        st_internal::set_error("st_region_write_chunk_nbt: invalid arguments");
        return false;
    }

    try {
        size_t nbt_size = 0;
        uint8_t* nbt_ptr = st_nbt_write(root, "", &nbt_size);
        if (nbt_ptr == nullptr) return false;
        std::unique_ptr<uint8_t, decltype(&st_release_bytes)> nbt_guard(nbt_ptr, &st_release_bytes);

        size_t comp_size = 0;
        uint8_t* comp_ptr = st_deflate_zlib(nbt_guard.get(), nbt_size, 6, &comp_size);
        nbt_guard.reset();
        if (comp_ptr == nullptr) return false;
        std::unique_ptr<uint8_t, decltype(&st_release_bytes)> comp_guard(comp_ptr, &st_release_bytes);

        if (comp_size > 0xFFFFFFFFu - 1u) {
            st_internal::set_error("st_region_write_chunk_nbt: compressed chunk exceeds 32-bit length");
            return false;
        }

        const uint64_t total_data_bytes = 5ull + static_cast<uint64_t>(comp_size);
        const uint64_t sectors_needed_u64 =
            (total_data_bytes + ST_REGION_SECTOR_BYTES - 1) / ST_REGION_SECTOR_BYTES;
        if (sectors_needed_u64 == 0 || sectors_needed_u64 > ST_REGION_MAX_SECTORS) {
            st_internal::set_error("st_region_write_chunk_nbt: chunk requires %llu sectors (max %d)",
                                   static_cast<unsigned long long>(sectors_needed_u64),
                                   ST_REGION_MAX_SECTORS);
            return false;
        }
        const uint8_t sectors_needed = static_cast<uint8_t>(sectors_needed_u64);

        std::vector<uint8_t> cand = region->sector_used;
        const size_t idx = chunk_slot_index(local_x, local_z);
        const uint32_t old_loc = region->locations[idx];
        if (old_loc != 0) {
            mark_sectors(cand, old_loc >> 8, old_loc & 0xFFu, 0);
        }

        uint32_t new_off = 0;
        if (!find_or_extend_sectors(cand, sectors_needed, &new_off)) {
            st_internal::set_error("st_region_write_chunk_nbt: sector offset exceeds 24-bit limit");
            return false;
        }
        mark_sectors(cand, new_off, sectors_needed, 1);

        uint8_t hdr[5];
        st_internal::write_be32(hdr, static_cast<uint32_t>(comp_size + 1u));
        hdr[4] = static_cast<uint8_t>(ST_COMP_ZLIB);

        const int64_t disk_offset = static_cast<int64_t>(new_off) * ST_REGION_SECTOR_BYTES;
        const uint64_t pad_bytes = static_cast<uint64_t>(sectors_needed) * ST_REGION_SECTOR_BYTES - total_data_bytes;
        if (!st_internal::file_seek(region->file, disk_offset, SEEK_SET) ||
            !write_exact(region->file, hdr, sizeof(hdr)) ||
            !write_exact(region->file, comp_guard.get(), comp_size) ||
            !write_zero_bytes(region->file, pad_bytes)) {
            st_internal::set_error("st_region_write_chunk_nbt: failed writing chunk data to disk");
            return false;
        }

        const uint32_t new_loc = (new_off << 8) | static_cast<uint32_t>(sectors_needed);
        if (!write_slot_header(region->file, idx, new_loc, timestamp_sec)) {
            st_internal::set_error("st_region_write_chunk_nbt: failed updating region header");
            return false;
        }

        region->sector_used = std::move(cand);
        region->locations[idx] = new_loc;
        region->timestamps[idx] = timestamp_sec;
        st_internal::clear_error();
        return true;
    } catch (const std::bad_alloc&) {
        st_internal::set_error("st_region_write_chunk_nbt: out of memory");
        return false;
    } catch (...) {
        st_internal::set_error("st_region_write_chunk_nbt: unexpected internal error");
        return false;
    }
}

bool st_region_delete_chunk(st_region* region, int local_x, int local_z) {
    if (region == nullptr || region->file == nullptr || !valid_local_coords(local_x, local_z)) {
        st_internal::set_error("st_region_delete_chunk: invalid region or coordinates (%d, %d)",
                               local_x, local_z);
        return false;
    }

    const size_t idx = chunk_slot_index(local_x, local_z);
    const uint32_t old_loc = region->locations[idx];
    if (!write_slot_header(region->file, idx, 0, 0)) {
        st_internal::set_error("st_region_delete_chunk: failed clearing header slot");
        return false;
    }

    if (old_loc != 0) {
        mark_sectors(region->sector_used, old_loc >> 8, old_loc & 0xFFu, 0);
    }
    region->locations[idx] = 0;
    region->timestamps[idx] = 0;
    st_internal::clear_error();
    return true;
}

} // extern "C"
