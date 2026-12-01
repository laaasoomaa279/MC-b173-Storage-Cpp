#include "internal.hpp"

#include <array>
#include <new>

namespace {

constexpr std::array<uint16_t, 29> kLenBase = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
};
constexpr std::array<uint8_t, 29> kLenExtra = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
    3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
};
constexpr std::array<uint16_t, 30> kDistBase = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
};
constexpr std::array<uint8_t, 30> kDistExtra = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
    7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
};
constexpr std::array<uint8_t, 19> kCodeLenOrder = {
    16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
};

struct BitReader {
    const uint8_t* data     = nullptr;
    size_t         size     = 0;
    size_t         pos      = 0;
    uint64_t       bitbuf   = 0;
    int            bitcount = 0;

    bool ensure_bits(int n) noexcept {
        while (bitcount < n) {
            if (pos >= size) return false;
            bitbuf |= static_cast<uint64_t>(data[pos++]) << bitcount;
            bitcount += 8;
        }
        return true;
    }

    bool read_bits(int n, uint32_t& out) noexcept {
        if (n == 0) { out = 0; return true; }
        if (n < 0 || n > 25 || !ensure_bits(n)) return false;
        out = static_cast<uint32_t>(bitbuf & ((1ULL << n) - 1ULL));
        bitbuf >>= n;
        bitcount -= n;
        return true;
    }

    void align_to_byte() noexcept {
        const int drop = bitcount & 7;
        bitbuf >>= drop;
        bitcount -= drop;
        pos -= static_cast<size_t>(bitcount / 8);
        bitbuf = 0;
        bitcount = 0;
    }
};

struct HuffTable {
    static constexpr int MAXBITS = 15;
    uint16_t count[MAXBITS + 1]{};
    uint16_t symbol[288]{};

    bool build(const uint8_t* lengths, int num_syms) noexcept {
        if (lengths == nullptr || num_syms < 0 || num_syms > 288) return false;
        std::memset(count, 0, sizeof(count));
        for (int i = 0; i < num_syms; ++i) {
            if (lengths[i] > MAXBITS) return false;
            ++count[lengths[i]];
        }
        if (count[0] == static_cast<uint16_t>(num_syms)) return true;

        int left = 1;
        for (int len = 1; len <= MAXBITS; ++len) {
            left = (left << 1) - static_cast<int>(count[len]);
            if (left < 0) return false;
        }
        uint16_t offs[MAXBITS + 1]{};
        for (int len = 1; len < MAXBITS; ++len) {
            offs[len + 1] = static_cast<uint16_t>(offs[len] + count[len]);
        }
        for (int sym = 0; sym < num_syms; ++sym) {
            if (lengths[sym] != 0u) symbol[offs[lengths[sym]]++] = static_cast<uint16_t>(sym);
        }
        return true;
    }

    bool decode(BitReader& br, int& out_sym) const noexcept {
        int code = 0, first = 0, index = 0;
        for (int len = 1; len <= MAXBITS; ++len) {
            uint32_t bit = 0;
            if (!br.read_bits(1, bit)) return false;
            code |= static_cast<int>(bit);
            const int cnt = static_cast<int>(count[len]);
            if (code - cnt < first) {
                out_sym = static_cast<int>(symbol[index + (code - first)]);
                return true;
            }
            index += cnt;
            first = (first + cnt) << 1;
            code <<= 1;
        }
        return false;
    }
};

void build_fixed_tables(HuffTable& litlen, HuffTable& dist) noexcept {
    uint8_t ll_lens[288];
    for (int i = 0; i <= 143; ++i) ll_lens[i] = 8;
    for (int i = 144; i <= 255; ++i) ll_lens[i] = 9;
    for (int i = 256; i <= 279; ++i) ll_lens[i] = 7;
    for (int i = 280; i <= 287; ++i) ll_lens[i] = 8;
    litlen.build(ll_lens, 288);

    uint8_t d_lens[32];
    std::memset(d_lens, 5, sizeof(d_lens));
    dist.build(d_lens, 32);
}

bool decode_dynamic_tables(BitReader& br, HuffTable& litlen, HuffTable& dist) noexcept {
    uint32_t raw_hlit = 0, raw_hdist = 0, raw_hclen = 0;
    if (!br.read_bits(5, raw_hlit) || !br.read_bits(5, raw_hdist) || !br.read_bits(4, raw_hclen)) {
        st_internal::set_error("DEFLATE: truncated dynamic Huffman header");
        return false;
    }
    const int hlit = 257 + static_cast<int>(raw_hlit);
    const int hdist = 1 + static_cast<int>(raw_hdist);
    const int hclen = 4 + static_cast<int>(raw_hclen);
    if (hlit > 286 || hdist > 30) {
        st_internal::set_error("DEFLATE: invalid dynamic table sizes (hlit=%d, hdist=%d)", hlit, hdist);
        return false;
    }

    uint8_t cl_lens[19]{};
    for (int i = 0; i < hclen; ++i) {
        uint32_t val = 0;
        if (!br.read_bits(3, val)) {
            st_internal::set_error("DEFLATE: truncated code-length alphabet");
            return false;
        }
        cl_lens[kCodeLenOrder[i]] = static_cast<uint8_t>(val);
    }

    HuffTable cl_table;
    if (!cl_table.build(cl_lens, 19)) {
        st_internal::set_error("DEFLATE: oversubscribed code-length Huffman tree");
        return false;
    }

    uint8_t lengths[286 + 30]{};
    const int total = hlit + hdist;
    int idx = 0;
    while (idx < total) {
        int sym = 0;
        if (!cl_table.decode(br, sym)) {
            st_internal::set_error("DEFLATE: invalid code-length symbol");
            return false;
        }
        if (sym < 16) {
            lengths[idx++] = static_cast<uint8_t>(sym);
        } else if (sym == 16) {
            uint32_t extra = 0;
            if (idx == 0 || !br.read_bits(2, extra)) {
                st_internal::set_error("DEFLATE: invalid or truncated repeat code 16");
                return false;
            }
            const int rep = 3 + static_cast<int>(extra);
            if (idx + rep > total) {
                st_internal::set_error("DEFLATE: repeat code 16 exceeds total lengths");
                return false;
            }
            const uint8_t prev_len = lengths[idx - 1];
            for (int r = 0; r < rep; ++r) lengths[idx++] = prev_len;
        } else if (sym == 17 || sym == 18) {
            const int ebits = (sym == 17) ? 3 : 7;
            const int base = (sym == 17) ? 3 : 11;
            uint32_t extra = 0;
            if (!br.read_bits(ebits, extra)) {
                st_internal::set_error("DEFLATE: truncated zero-repeat code %d", sym);
                return false;
            }
            const int rep = base + static_cast<int>(extra);
            if (idx + rep > total) {
                st_internal::set_error("DEFLATE: zero-repeat code %d exceeds total lengths", sym);
                return false;
            }
            for (int r = 0; r < rep; ++r) lengths[idx++] = 0;
        } else {
            st_internal::set_error("DEFLATE: invalid code-length symbol %d", sym);
            return false;
        }
    }

    if (lengths[256] == 0u || !litlen.build(lengths, hlit) || !dist.build(lengths + hlit, hdist)) {
        st_internal::set_error("DEFLATE: invalid dynamic Huffman trees");
        return false;
    }
    return true;
}

bool decode_huffman_block(BitReader& br, const HuffTable& litlen, const HuffTable& dist_tbl, std::vector<uint8_t>& out) {
    for (;;) {
        int sym = 0;
        if (!litlen.decode(br, sym)) {
            st_internal::set_error("DEFLATE: invalid literal/length Huffman code");
            return false;
        }
        if (sym < 256) {
            if (out.size() >= st_internal::DEFLATE_MAX_OUTPUT_SIZE) {
                st_internal::set_error("DEFLATE: output exceeds safety limit");
                return false;
            }
            out.push_back(static_cast<uint8_t>(sym));
        } else if (sym == 256) {
            return true;
        } else {
            if (sym > 285) {
                st_internal::set_error("DEFLATE: invalid length symbol %d", sym);
                return false;
            }
            const int lidx = sym - 257;
            uint32_t lextra = 0;
            if (!br.read_bits(kLenExtra[lidx], lextra)) {
                st_internal::set_error("DEFLATE: truncated length extra bits");
                return false;
            }
            const size_t length = static_cast<size_t>(kLenBase[lidx]) + static_cast<size_t>(lextra);

            int dsym = 0;
            uint32_t dextra = 0;
            if (!dist_tbl.decode(br, dsym) || dsym >= 30 || !br.read_bits(kDistExtra[dsym], dextra)) {
                st_internal::set_error("DEFLATE: invalid or truncated distance code");
                return false;
            }
            const size_t dist = static_cast<size_t>(kDistBase[dsym]) + static_cast<size_t>(dextra);
            if (dist == 0u || dist > out.size()) {
                st_internal::set_error("DEFLATE: invalid back-reference distance %llu",
                                       static_cast<unsigned long long>(dist));
                return false;
            }
            if (length > st_internal::DEFLATE_MAX_OUTPUT_SIZE - out.size()) {
                st_internal::set_error("DEFLATE: output exceeds safety limit");
                return false;
            }
            const size_t base = out.size();
            out.resize(base + length);
            for (size_t i = 0; i < length; ++i) {
                out[base + i] = out[base + i - dist];
            }
        }
    }
}

bool decode_stored_block(BitReader& br, std::vector<uint8_t>& out) {
    br.align_to_byte();
    if (br.pos > br.size || br.size - br.pos < 4u) {
        st_internal::set_error("DEFLATE: truncated stored block header");
        return false;
    }
    const uint16_t len = st_internal::read_le16(br.data + br.pos);
    const uint16_t nlen = st_internal::read_le16(br.data + br.pos + 2);
    br.pos += 4u;
    if ((len ^ 0xFFFFu) != nlen) {
        st_internal::set_error("DEFLATE: stored block LEN/NLEN mismatch");
        return false;
    }
    if (static_cast<size_t>(len) > br.size - br.pos) {
        st_internal::set_error("DEFLATE: truncated stored block payload");
        return false;
    }
    if (static_cast<size_t>(len) > st_internal::DEFLATE_MAX_OUTPUT_SIZE - out.size()) {
        st_internal::set_error("DEFLATE: output exceeds safety limit");
        return false;
    }
    out.insert(out.end(), br.data + br.pos, br.data + br.pos + len);
    br.pos += static_cast<size_t>(len);
    return true;
}

bool skip_cstring(const uint8_t* src, size_t& off, size_t end, const char* field_name) noexcept {
    while (off < end && src[off] != 0u) ++off;
    if (off >= end) {
        st_internal::set_error("st_inflate_gzip: unterminated %s field", field_name);
        return false;
    }
    ++off;
    return true;
}

} // namespace

namespace st_internal {

bool deflate_raw_decompress(const uint8_t* src, size_t src_size, std::vector<uint8_t>& out, size_t* out_consumed) {
    out.clear();
    if (out_consumed != nullptr) *out_consumed = 0;
    if (src == nullptr || src_size == 0u) {
        set_error("DEFLATE: empty or null compressed stream");
        return false;
    }

    BitReader br{src, src_size};
    uint32_t bfinal = 0;
    do {
        uint32_t btype = 0;
        if (!br.read_bits(1, bfinal) || !br.read_bits(2, btype)) {
            set_error("DEFLATE: unexpected end of stream in block header");
            return false;
        }
        if (btype == 0u) {
            if (!decode_stored_block(br, out)) return false;
        } else if (btype == 1u) {
            HuffTable litlen, dist;
            build_fixed_tables(litlen, dist);
            if (!decode_huffman_block(br, litlen, dist, out)) return false;
        } else if (btype == 2u) {
            HuffTable litlen, dist;
            if (!decode_dynamic_tables(br, litlen, dist) || !decode_huffman_block(br, litlen, dist, out)) {
                return false;
            }
        } else {
            set_error("DEFLATE: reserved block type 3");
            return false;
        }
    } while (bfinal == 0u);

    br.align_to_byte();
    if (out_consumed != nullptr) *out_consumed = br.pos;
    return true;
}

} // namespace st_internal

extern "C" uint8_t* st_inflate_zlib(const uint8_t* src, size_t src_size, size_t* out_size) {
    if (out_size != nullptr) *out_size = 0;
    if (src == nullptr || src_size < 6u) {
        st_internal::set_error("st_inflate_zlib: null or truncated input (%llu bytes)",
                               static_cast<unsigned long long>(src_size));
        return nullptr;
    }
    const uint8_t cmf = src[0], flg = src[1];
    if ((cmf & 0x0Fu) != 8u || ((cmf >> 4) & 0x0Fu) > 7u) {
        st_internal::set_error("st_inflate_zlib: invalid CMF header (0x%02X)", cmf);
        return nullptr;
    }
    if (((static_cast<uint16_t>(cmf) << 8) | flg) % 31u != 0u || (flg & 0x20u) != 0u) {
        st_internal::set_error("st_inflate_zlib: invalid FLG (FCHECK/FDICT)");
        return nullptr;
    }
    try {
        std::vector<uint8_t> out;
        size_t consumed = 0;
        if (!st_internal::deflate_raw_decompress(src + 2, src_size - 6u, out, &consumed)) return nullptr;
        if (2u + consumed + 4u != src_size) {
            st_internal::set_error("st_inflate_zlib: stream length mismatch");
            return nullptr;
        }
        const uint32_t exp_adler = st_internal::read_be32(src + 2u + consumed);
        const uint32_t act_adler = st_adler32(1u, out.data(), out.size());
        if (exp_adler != act_adler) {
            st_internal::set_error("st_inflate_zlib: Adler-32 mismatch (0x%08X != 0x%08X)", exp_adler, act_adler);
            return nullptr;
        }
        uint8_t* result = st_internal::vector_to_owned_bytes(out, out_size);
        if (result != nullptr) st_internal::clear_error();
        return result;
    } catch (const std::bad_alloc&) {
        st_internal::set_error("st_inflate_zlib: out of memory");
    } catch (...) {
        st_internal::set_error("st_inflate_zlib: unexpected failure");
    }
    if (out_size != nullptr) *out_size = 0;
    return nullptr;
}

extern "C" uint8_t* st_inflate_gzip(const uint8_t* src, size_t src_size, size_t* out_size) {
    if (out_size != nullptr) *out_size = 0;
    if (src == nullptr || src_size < 18u) {
        st_internal::set_error("st_inflate_gzip: null or truncated input (%llu bytes)",
                               static_cast<unsigned long long>(src_size));
        return nullptr;
    }
    if (src[0] != 0x1Fu || src[1] != 0x8Bu || src[2] != 8u || (src[3] & 0xE0u) != 0u) {
        st_internal::set_error("st_inflate_gzip: invalid Gzip header");
        return nullptr;
    }

    const uint8_t flg = src[3];
    const size_t payload_end = src_size - 8u;
    size_t off = 10u;

    if ((flg & 0x04u) != 0u) {
        if (payload_end - off < 2u) { st_internal::set_error("st_inflate_gzip: truncated FEXTRA"); return nullptr; }
        const uint16_t xlen = st_internal::read_le16(src + off);
        off += 2u;
        if (payload_end - off < static_cast<size_t>(xlen)) { st_internal::set_error("st_inflate_gzip: truncated FEXTRA"); return nullptr; }
        off += static_cast<size_t>(xlen);
    }
    if ((flg & 0x08u) != 0u && !skip_cstring(src, off, payload_end, "FNAME")) return nullptr;
    if ((flg & 0x10u) != 0u && !skip_cstring(src, off, payload_end, "FCOMMENT")) return nullptr;
    if ((flg & 0x02u) != 0u) {
        if (payload_end - off < 2u) { st_internal::set_error("st_inflate_gzip: truncated FHCRC"); return nullptr; }
        if (st_internal::read_le16(src + off) != static_cast<uint16_t>(st_crc32(0u, src, off) & 0xFFFFu)) {
            st_internal::set_error("st_inflate_gzip: header FHCRC mismatch");
            return nullptr;
        }
        off += 2u;
    }
    if (off >= payload_end) {
        st_internal::set_error("st_inflate_gzip: missing DEFLATE payload");
        return nullptr;
    }

    try {
        std::vector<uint8_t> out;
        size_t consumed = 0;
        if (!st_internal::deflate_raw_decompress(src + off, payload_end - off, out, &consumed)) return nullptr;
        if (off + consumed != payload_end) {
            st_internal::set_error("st_inflate_gzip: trailing bytes after DEFLATE payload");
            return nullptr;
        }
        const uint32_t exp_crc = st_internal::read_le32(src + payload_end);
        const uint32_t exp_isize = st_internal::read_le32(src + payload_end + 4u);
        const uint32_t act_crc = st_crc32(0u, out.data(), out.size());
        const uint32_t act_isize = static_cast<uint32_t>(out.size() & 0xFFFFFFFFu);
        if (exp_crc != act_crc || exp_isize != act_isize) {
            st_internal::set_error("st_inflate_gzip: trailer CRC-32/ISIZE mismatch");
            return nullptr;
        }
        uint8_t* result = st_internal::vector_to_owned_bytes(out, out_size);
        if (result != nullptr) st_internal::clear_error();
        return result;
    } catch (const std::bad_alloc&) {
        st_internal::set_error("st_inflate_gzip: out of memory");
    } catch (...) {
        st_internal::set_error("st_inflate_gzip: unexpected failure");
    }
    if (out_size != nullptr) *out_size = 0;
    return nullptr;
}
