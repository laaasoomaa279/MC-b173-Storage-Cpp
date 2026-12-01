#include "internal.hpp"

#include <array>
#include <cstdarg>
#include <limits>

namespace {

thread_local char tls_error_buf[512] = "";

constexpr std::array<uint32_t, 256> make_crc32_table() noexcept {
    std::array<uint32_t, 256> table{};
    for (uint32_t i = 0; i < 256u; ++i) {
        uint32_t c = i;
        for (int k = 0; k < 8; ++k) {
            c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        }
        table[i] = c;
    }
    return table;
}

constexpr std::array<uint32_t, 256> kCrc32Table = make_crc32_table();

} // namespace

namespace st_internal {

void set_error(const char* fmt, ...) {
    if (fmt == nullptr) {
        tls_error_buf[0] = '\0';
        return;
    }
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(tls_error_buf, sizeof(tls_error_buf), fmt, args);
    va_end(args);
    tls_error_buf[sizeof(tls_error_buf) - 1] = '\0';
}

void clear_error() {
    tls_error_buf[0] = '\0';
}

const char* get_error() {
    return tls_error_buf;
}

uint8_t* alloc_bytes(size_t size) {
    const size_t alloc_sz = (size == 0u) ? 1u : size;
    uint8_t* ptr = static_cast<uint8_t*>(std::malloc(alloc_sz));
    if (ptr == nullptr) {
        set_error("Out of memory allocating %llu bytes",
                  static_cast<unsigned long long>(alloc_sz));
        return nullptr;
    }
    return ptr;
}

char* alloc_cstr(const std::string& text) {
    if (text.size() >= std::numeric_limits<size_t>::max()) {
        set_error("String length overflow");
        return nullptr;
    }
    char* ptr = reinterpret_cast<char*>(alloc_bytes(text.size() + 1u));
    if (ptr == nullptr) {
        return nullptr;
    }
    if (!text.empty()) {
        std::memcpy(ptr, text.data(), text.size());
    }
    ptr[text.size()] = '\0';
    return ptr;
}

uint8_t* vector_to_owned_bytes(const std::vector<uint8_t>& vec, size_t* out_size) {
    uint8_t* ptr = alloc_bytes(vec.size());
    if (ptr == nullptr) {
        if (out_size != nullptr) {
            *out_size = 0;
        }
        return nullptr;
    }
    if (!vec.empty()) {
        std::memcpy(ptr, vec.data(), vec.size());
    }
    if (out_size != nullptr) {
        *out_size = vec.size();
    }
    return ptr;
}

} // namespace st_internal

extern "C" const char* st_last_error(void) {
    return st_internal::get_error();
}

extern "C" void st_release_bytes(void* data) {
    std::free(data);
}

extern "C" uint32_t st_crc32(uint32_t crc, const uint8_t* data, size_t size) {
    if (data == nullptr || size == 0u) {
        return crc;
    }
    uint32_t c = ~crc;
    for (size_t i = 0; i < size; ++i) {
        c = kCrc32Table[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
    }
    return ~c;
}

extern "C" uint32_t st_adler32(uint32_t adler, const uint8_t* data, size_t size) {
    if (data == nullptr || size == 0u) {
        return adler;
    }
    constexpr uint32_t MOD_ADLER = 65521u;
    constexpr size_t   NMAX      = 5552u;

    uint32_t s1 = adler & 0xFFFFu;
    uint32_t s2 = (adler >> 16) & 0xFFFFu;

    size_t remaining = size;
    const uint8_t* ptr = data;
    while (remaining > 0u) {
        const size_t chunk = (remaining < NMAX) ? remaining : NMAX;
        remaining -= chunk;
        for (size_t i = 0; i < chunk; ++i) {
            s1 += ptr[i];
            s2 += s1;
        }
        ptr += chunk;
        s1 %= MOD_ADLER;
        s2 %= MOD_ADLER;
    }
    return (s2 << 16) | s1;
}
