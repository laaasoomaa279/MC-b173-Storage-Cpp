#include "internal.hpp"

#include <algorithm>
#include <array>
#include <new>
#include <queue>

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

uint32_t reverse_bits(uint32_t code, int len) noexcept {
    uint32_t rev = 0;
    for (int i = 0; i < len; ++i) { rev = (rev << 1) | (code & 1u); code >>= 1; }
    return rev;
}

struct BitWriter {
    std::vector<uint8_t>& out;
    uint64_t bitbuf = 0;
    int bitcount = 0;
    explicit BitWriter(std::vector<uint8_t>& dst) noexcept : out(dst) {}
    void write_bits(uint32_t bits, int n) {
        if (n <= 0) return;
        bitbuf |= (static_cast<uint64_t>(bits) & ((1ULL << n) - 1ULL)) << bitcount;
        bitcount += n;
        while (bitcount >= 8) { out.push_back(static_cast<uint8_t>(bitbuf & 0xFFu)); bitbuf >>= 8; bitcount -= 8; }
    }
    void flush_to_byte() {
        if (bitcount > 0) { out.push_back(static_cast<uint8_t>(bitbuf & 0xFFu)); bitbuf = 0; bitcount = 0; }
    }
};

struct Token { uint16_t lit_or_len; uint16_t dist; };
struct ClCmd { uint8_t sym; uint8_t ebits; uint8_t eval; };

void encode_length(uint16_t len, uint16_t& sym, uint8_t& ebits, uint32_t& eval) noexcept {
    if (len == 258u) { sym = 285u; ebits = 0u; eval = 0u; return; }
    for (int i = 27; i >= 0; --i) {
        if (len >= kLenBase[i]) {
            sym = static_cast<uint16_t>(257 + i); ebits = kLenExtra[i]; eval = static_cast<uint32_t>(len - kLenBase[i]);
            return;
        }
    }
    sym = 257u; ebits = 0u; eval = 0u;
}

void encode_dist(uint16_t dist, uint16_t& sym, uint8_t& ebits, uint32_t& eval) noexcept {
    for (int i = 29; i >= 0; --i) {
        if (dist >= kDistBase[i]) {
            sym = static_cast<uint16_t>(i); ebits = kDistExtra[i]; eval = static_cast<uint32_t>(dist - kDistBase[i]);
            return;
        }
    }
    sym = 0u; ebits = 0u; eval = 0u;
}

void build_canonical_codes(const uint8_t* lengths, int num_syms, int max_bits, uint16_t* codes) noexcept {
    uint16_t bl_count[16]{};
    for (int i = 0; i < num_syms; ++i) if (lengths[i] > 0u) ++bl_count[lengths[i]];
    uint32_t code = 0, next_code[16]{};
    for (int b = 1; b <= max_bits; ++b) { code = (code + bl_count[b - 1]) << 1; next_code[b] = code; }
    for (int s = 0; s < num_syms; ++s) {
        const uint8_t len = lengths[s];
        codes[s] = (len > 0u) ? static_cast<uint16_t>(reverse_bits(next_code[len]++, len)) : 0u;
    }
}

void build_limited_huffman(const uint32_t* freqs, int num_syms, int max_bits, uint8_t* out_lens) {
    std::memset(out_lens, 0, static_cast<size_t>(num_syms));
    std::vector<int> active;
    active.reserve(static_cast<size_t>(num_syms));
    for (int i = 0; i < num_syms; ++i) if (freqs[i] > 0u) active.push_back(i);
    if (active.empty()) return;
    if (active.size() == 1u) { out_lens[active[0]] = 1u; return; }

    struct Node { uint64_t freq; int16_t left, right, sym; uint8_t rank; };
    std::vector<Node> nodes;
    nodes.reserve(active.size() * 2u - 1u);
    auto cmp = [&nodes](int a, int b) {
        return (nodes[a].freq != nodes[b].freq) ? (nodes[a].freq > nodes[b].freq) : (nodes[a].rank > nodes[b].rank);
    };
    std::priority_queue<int, std::vector<int>, decltype(cmp)> pq(cmp);
    for (int s : active) {
        pq.push(static_cast<int>(nodes.size()));
        nodes.push_back(Node{freqs[s], -1, -1, static_cast<int16_t>(s), 0u});
    }
    while (pq.size() > 1u) {
        const int a = pq.top(); pq.pop();
        const int b = pq.top(); pq.pop();
        const uint8_t r = static_cast<uint8_t>(std::max(nodes[a].rank, nodes[b].rank) + 1u);
        pq.push(static_cast<int>(nodes.size()));
        nodes.push_back(Node{nodes[a].freq + nodes[b].freq, static_cast<int16_t>(a), static_cast<int16_t>(b), -1, r});
    }

    std::vector<std::pair<int, uint8_t>> stack;
    stack.reserve(active.size() * 2u);
    stack.emplace_back(pq.top(), static_cast<uint8_t>(0));
    while (!stack.empty()) {
        const auto [nid, depth] = stack.back();
        stack.pop_back();
        const Node& nd = nodes[nid];
        if (nd.sym >= 0) {
            out_lens[nd.sym] = (depth > max_bits) ? static_cast<uint8_t>(max_bits) : depth;
        } else {
            stack.emplace_back(nd.left, static_cast<uint8_t>(depth + 1u));
            stack.emplace_back(nd.right, static_cast<uint8_t>(depth + 1u));
        }
    }

    const uint32_t target = 1u << max_bits;
    uint32_t kraft = 0;
    for (int s : active) kraft += (1u << (max_bits - out_lens[s]));
    while (kraft > target) {
        int best = -1;
        for (int s : active) {
            if (out_lens[s] < max_bits &&
                (best < 0 || out_lens[s] > out_lens[best] || (out_lens[s] == out_lens[best] && freqs[s] < freqs[best]))) {
                best = s;
            }
        }
        ++out_lens[best];
        kraft -= (1u << (max_bits - out_lens[best]));
    }
    while (kraft < target) {
        const uint32_t deficit = target - kraft;
        int best = -1;
        for (int s : active) {
            if (out_lens[s] > 1u && (1u << (max_bits - out_lens[s])) <= deficit &&
                (best < 0 || out_lens[s] < out_lens[best] || (out_lens[s] == out_lens[best] && freqs[s] > freqs[best]))) {
                best = s;
            }
        }
        kraft += (1u << (max_bits - out_lens[best]));
        --out_lens[best];
    }
}

struct FixedTables {
    uint8_t ll_lens[288]{}, d_lens[32]{};
    uint16_t ll_codes[288]{}, d_codes[32]{};
    FixedTables() noexcept {
        for (int i = 0; i <= 143; ++i) ll_lens[i] = 8u;
        for (int i = 144; i <= 255; ++i) ll_lens[i] = 9u;
        for (int i = 256; i <= 279; ++i) ll_lens[i] = 7u;
        for (int i = 280; i <= 287; ++i) ll_lens[i] = 8u;
        build_canonical_codes(ll_lens, 288, 9, ll_codes);
        std::memset(d_lens, 5, sizeof(d_lens));
        build_canonical_codes(d_lens, 32, 5, d_codes);
    }
};

void emit_stored_block(BitWriter& bw, const uint8_t* data, uint16_t len, bool is_final) {
    bw.write_bits(is_final ? 1u : 0u, 1);
    bw.write_bits(0u, 2);
    bw.flush_to_byte();
    const uint16_t nlen = static_cast<uint16_t>(len ^ 0xFFFFu);
    bw.out.push_back(static_cast<uint8_t>(len & 0xFFu));
    bw.out.push_back(static_cast<uint8_t>((len >> 8) & 0xFFu));
    bw.out.push_back(static_cast<uint8_t>(nlen & 0xFFu));
    bw.out.push_back(static_cast<uint8_t>((nlen >> 8) & 0xFFu));
    if (len > 0u) bw.out.insert(bw.out.end(), data, data + len);
}

void emit_huffman_tokens(BitWriter& bw, const std::vector<Token>& tokens,
                         const uint8_t* ll_lens, const uint16_t* ll_codes,
                         const uint8_t* d_lens, const uint16_t* d_codes) {
    for (const Token& tok : tokens) {
        if (tok.dist == 0u) {
            bw.write_bits(ll_codes[tok.lit_or_len], ll_lens[tok.lit_or_len]);
        } else {
            uint16_t lsym = 0, dsym = 0; uint8_t lebits = 0, debits = 0; uint32_t leval = 0, deval = 0;
            encode_length(tok.lit_or_len, lsym, lebits, leval);
            encode_dist(tok.dist, dsym, debits, deval);
            bw.write_bits(ll_codes[lsym], ll_lens[lsym]); bw.write_bits(leval, lebits);
            bw.write_bits(d_codes[dsym], d_lens[dsym]); bw.write_bits(deval, debits);
        }
    }
    bw.write_bits(ll_codes[256], ll_lens[256]);
}

void rle_encode_lengths(const uint8_t* combined, int total, std::vector<ClCmd>& cmds, uint32_t cl_freq[19]) {
    cmds.clear();
    std::memset(cl_freq, 0, sizeof(uint32_t) * 19u);
    auto push = [&](uint8_t sym, uint8_t eb, uint8_t ev) { cmds.push_back(ClCmd{sym, eb, ev}); ++cl_freq[sym]; };
    int i = 0;
    while (i < total) {
        const uint8_t val = combined[i];
        int run = 1;
        while (i + run < total && combined[i + run] == val) ++run;
        i += run;
        if (val == 0u) {
            while (run >= 11) { const int k = std::min(run, 138); push(18u, 7u, static_cast<uint8_t>(k - 11)); run -= k; }
            if (run >= 3) { push(17u, 3u, static_cast<uint8_t>(run - 3)); run = 0; }
            while (run-- > 0) push(0u, 0u, 0u);
        } else {
            push(val, 0u, 0u); --run;
            while (run >= 3) { const int k = std::min(run, 6); push(16u, 2u, static_cast<uint8_t>(k - 3)); run -= k; }
            while (run-- > 0) push(val, 0u, 0u);
        }
    }
}

void flush_block(BitWriter& bw, const FixedTables& fixed, const std::vector<Token>& tokens,
                 const uint8_t* raw_ptr, uint16_t raw_len, bool use_dynamic, bool is_final) {
    uint32_t ll_freq[286]{}, d_freq[30]{};
    ll_freq[256] = 1u;
    uint64_t extra_bits = 0;
    for (const Token& tok : tokens) {
        if (tok.dist == 0u) {
            ++ll_freq[tok.lit_or_len];
        } else {
            uint16_t lsym = 0, dsym = 0; uint8_t lebits = 0, debits = 0; uint32_t leval = 0, deval = 0;
            encode_length(tok.lit_or_len, lsym, lebits, leval);
            encode_dist(tok.dist, dsym, debits, deval);
            ++ll_freq[lsym]; ++d_freq[dsym];
            extra_bits += static_cast<uint64_t>(lebits) + debits;
        }
    }

    const uint64_t pad_bits = static_cast<uint64_t>((8 - ((bw.bitcount + 3) & 7)) & 7);
    const uint64_t stored_bits = 3u + pad_bits + 32u + static_cast<uint64_t>(raw_len) * 8u;
    uint64_t fixed_bits = 3u + extra_bits;
    for (int s = 0; s < 286; ++s) fixed_bits += static_cast<uint64_t>(ll_freq[s]) * fixed.ll_lens[s];
    for (int d = 0; d < 30; ++d) fixed_bits += static_cast<uint64_t>(d_freq[d]) * 5u;

    if (!use_dynamic) {
        if (stored_bits <= fixed_bits) { emit_stored_block(bw, raw_ptr, raw_len, is_final); return; }
        bw.write_bits(is_final ? 1u : 0u, 1); bw.write_bits(1u, 2);
        emit_huffman_tokens(bw, tokens, fixed.ll_lens, fixed.ll_codes, fixed.d_lens, fixed.d_codes);
        return;
    }

    uint8_t ll_lens[286]{}, d_lens[30]{}, cl_lens[19]{};
    build_limited_huffman(ll_freq, 286, 15, ll_lens);
    build_limited_huffman(d_freq, 30, 15, d_lens);
    int hlit = 286; while (hlit > 257 && ll_lens[hlit - 1] == 0u) --hlit;
    int hdist = 30; while (hdist > 1 && d_lens[hdist - 1] == 0u) --hdist;

    uint8_t combined[286 + 30]{};
    std::memcpy(combined, ll_lens, static_cast<size_t>(hlit));
    std::memcpy(combined + hlit, d_lens, static_cast<size_t>(hdist));

    std::vector<ClCmd> cl_cmds;
    cl_cmds.reserve(static_cast<size_t>(hlit + hdist));
    uint32_t cl_freq[19]{};
    rle_encode_lengths(combined, hlit + hdist, cl_cmds, cl_freq);
    build_limited_huffman(cl_freq, 19, 7, cl_lens);
    int hclen = 19; while (hclen > 4 && cl_lens[kCodeLenOrder[hclen - 1]] == 0u) --hclen;

    uint64_t dyn_bits = 3u + 14u + static_cast<uint64_t>(hclen) * 3u + extra_bits;
    for (const ClCmd& c : cl_cmds) dyn_bits += static_cast<uint64_t>(cl_lens[c.sym]) + c.ebits;
    for (int s = 0; s < hlit; ++s) dyn_bits += static_cast<uint64_t>(ll_freq[s]) * ll_lens[s];
    for (int d = 0; d < hdist; ++d) dyn_bits += static_cast<uint64_t>(d_freq[d]) * d_lens[d];

    if (stored_bits <= fixed_bits && stored_bits <= dyn_bits) {
        emit_stored_block(bw, raw_ptr, raw_len, is_final);
    } else if (fixed_bits <= dyn_bits) {
        bw.write_bits(is_final ? 1u : 0u, 1); bw.write_bits(1u, 2);
        emit_huffman_tokens(bw, tokens, fixed.ll_lens, fixed.ll_codes, fixed.d_lens, fixed.d_codes);
    } else {
        uint16_t ll_codes[286]{}, d_codes[30]{}, cl_codes[19]{};
        build_canonical_codes(ll_lens, hlit, 15, ll_codes);
        build_canonical_codes(d_lens, hdist, 15, d_codes);
        build_canonical_codes(cl_lens, 19, 7, cl_codes);

        bw.write_bits(is_final ? 1u : 0u, 1); bw.write_bits(2u, 2);
        bw.write_bits(static_cast<uint32_t>(hlit - 257), 5);
        bw.write_bits(static_cast<uint32_t>(hdist - 1), 5);
        bw.write_bits(static_cast<uint32_t>(hclen - 4), 4);
        for (int i = 0; i < hclen; ++i) bw.write_bits(cl_lens[kCodeLenOrder[i]], 3);
        for (const ClCmd& c : cl_cmds) { bw.write_bits(cl_codes[c.sym], cl_lens[c.sym]); bw.write_bits(c.eval, c.ebits); }
        emit_huffman_tokens(bw, tokens, ll_lens, ll_codes, d_lens, d_codes);
    }
}

uint8_t* deflate_container(const uint8_t* src, size_t src_size, int level, size_t* out_size, bool gzip) {
    if (out_size != nullptr) *out_size = 0;
    const char* api = gzip ? "st_deflate_gzip" : "st_deflate_zlib";
    if (src == nullptr && src_size > 0u) {
        st_internal::set_error("%s: null input with non-zero size", api);
        return nullptr;
    }
    const int lv = (level < 0) ? 6 : ((level > 9) ? 9 : level);
    try {
        std::vector<uint8_t> out;
        out.reserve(src_size / 2u + 24u);
        if (gzip) {
            const uint8_t xfl = (lv >= 9) ? 2u : ((lv <= 1) ? 4u : 0u);
            const uint8_t hdr[10] = {0x1Fu, 0x8Bu, 0x08u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, xfl, 0xFFu};
            out.insert(out.end(), hdr, hdr + 10u);
        } else {
            const uint8_t cmf = 0x78u;
            const uint8_t flevel = (lv <= 1) ? 0u : ((lv <= 5) ? 1u : ((lv == 6) ? 2u : 3u));
            uint8_t flg = static_cast<uint8_t>(flevel << 6);
            const uint16_t chk = static_cast<uint16_t>((static_cast<uint16_t>(cmf) << 8) | flg);
            flg = static_cast<uint8_t>(flg + ((31u - (chk % 31u)) % 31u));
            out.push_back(cmf);
            out.push_back(flg);
        }
        if (!st_internal::deflate_raw_compress(src, src_size, lv, out)) return nullptr;
        if (gzip) {
            st_internal::append_le32(out, st_crc32(0u, src, src_size));
            st_internal::append_le32(out, static_cast<uint32_t>(src_size & 0xFFFFFFFFu));
        } else {
            st_internal::append_be32(out, st_adler32(1u, src, src_size));
        }
        uint8_t* result = st_internal::vector_to_owned_bytes(out, out_size);
        if (result != nullptr) st_internal::clear_error();
        return result;
    } catch (const std::bad_alloc&) {
        st_internal::set_error("%s: out of memory", api);
    } catch (...) {
        st_internal::set_error("%s: unexpected failure", api);
    }
    if (out_size != nullptr) *out_size = 0;
    return nullptr;
}

} // namespace

namespace st_internal {

bool deflate_raw_compress(const uint8_t* src, size_t src_size, int level, std::vector<uint8_t>& out) {
    if (src == nullptr && src_size > 0u) {
        set_error("DEFLATE: null input with non-zero size");
        return false;
    }
    if (src_size == 0u) {
        static constexpr uint8_t kEmptyBlock[5] = {0x01u, 0x00u, 0x00u, 0xFFu, 0xFFu};
        out.insert(out.end(), kEmptyBlock, kEmptyBlock + 5u);
        return true;
    }

    BitWriter bw(out);
    if (level <= 0) {
        size_t pos = 0;
        while (pos < src_size) {
            const uint16_t chunk = static_cast<uint16_t>(std::min<size_t>(65535u, src_size - pos));
            emit_stored_block(bw, src + pos, chunk, pos + chunk == src_size);
            pos += chunk;
        }
        return true;
    }

    static constexpr int kMaxChains[10] = {0, 4, 8, 16, 24, 32, 48, 64, 96, 128};
    const int lv = (level > 9) ? 9 : level;
    const int max_chain = kMaxChains[lv];
    const bool use_dynamic = (lv >= 4), use_lazy = (lv >= 4);

    static constexpr size_t WSIZE = 32768u, WMASK = WSIZE - 1u, HASH_SIZE = 32768u;
    std::vector<int32_t> head(HASH_SIZE, -1), prev(WSIZE, -1);

    auto calc_hash = [src](size_t p) noexcept -> uint32_t {
        return ((static_cast<uint32_t>(src[p]) << 10) ^ (static_cast<uint32_t>(src[p + 1u]) << 5) ^
                static_cast<uint32_t>(src[p + 2u])) & (HASH_SIZE - 1u);
    };
    auto insert_hash = [&](size_t p) noexcept {
        if (p + 3u <= src_size) {
            const uint32_t h = calc_hash(p);
            prev[p & WMASK] = head[h];
            head[h] = static_cast<int32_t>(p);
        }
    };
    auto find_match = [&](size_t p, size_t& best_len, size_t& best_dist) noexcept {
        best_len = 0; best_dist = 0;
        if (p + 3u > src_size) return;
        const size_t max_len = std::min<size_t>(258u, src_size - p);
        int32_t cur = head[calc_hash(p)];
        int steps = max_chain;
        while (cur >= 0 && steps-- > 0) {
            const size_t cp = static_cast<size_t>(cur);
            if (p <= cp || p - cp > WSIZE) break;
            if ((best_len < 3u || src[cp + best_len] == src[p + best_len]) &&
                src[cp] == src[p] && src[cp + 1u] == src[p + 1u] && src[cp + 2u] == src[p + 2u]) {
                size_t len = 3u;
                while (len < max_len && src[cp + len] == src[p + len]) ++len;
                if (len > best_len) { best_len = len; best_dist = p - cp; if (best_len == max_len) break; }
            }
            cur = prev[cp & WMASK];
        }
    };

    const FixedTables fixed;
    std::vector<Token> tokens;
    tokens.reserve(32768u);
    size_t block_start = 0, block_raw = 0, pos = 0;

    while (pos < src_size) {
        if (tokens.size() >= 32768u || block_raw >= 65000u) {
            flush_block(bw, fixed, tokens, src + block_start, static_cast<uint16_t>(block_raw), use_dynamic, false);
            tokens.clear(); block_start = pos; block_raw = 0;
        }
        size_t best_len = 0, best_dist = 0;
        find_match(pos, best_len, best_dist);
        insert_hash(pos);

        if (best_len >= 3u && use_lazy && best_len < 32u && pos + 4u <= src_size) {
            size_t next_len = 0, next_dist = 0;
            find_match(pos + 1u, next_len, next_dist);
            if (next_len > best_len + 1u) {
                tokens.push_back(Token{src[pos], 0u}); ++block_raw; ++pos; continue;
            }
        }
        if (best_len >= 3u) {
            tokens.push_back(Token{static_cast<uint16_t>(best_len), static_cast<uint16_t>(best_dist)});
            for (size_t k = 1u; k < best_len; ++k) insert_hash(pos + k);
            block_raw += best_len; pos += best_len;
        } else {
            tokens.push_back(Token{src[pos], 0u}); ++block_raw; ++pos;
        }
    }

    flush_block(bw, fixed, tokens, src + block_start, static_cast<uint16_t>(block_raw), use_dynamic, true);
    bw.flush_to_byte();
    return true;
}

} // namespace st_internal

extern "C" uint8_t* st_deflate_zlib(const uint8_t* src, size_t src_size, int level, size_t* out_size) {
    return deflate_container(src, src_size, level, out_size, false);
}

extern "C" uint8_t* st_deflate_gzip(const uint8_t* src, size_t src_size, int level, size_t* out_size) {
    return deflate_container(src, src_size, level, out_size, true);
}
