#include "internal.hpp"

#include <climits>
#include <exception>
#include <memory>

namespace {

using st_internal::NBT_MAX_NESTING_DEPTH;
using st_internal::DEFLATE_MAX_OUTPUT_SIZE;

int8_t g_empty_ro = 0;
int8_t g_empty_rw = 0;

struct bytes_guard { uint8_t* ptr = nullptr; ~bytes_guard() { st_release_bytes(ptr); } };
struct file_guard {
    std::FILE* f = nullptr;
    ~file_guard() { if (f) std::fclose(f); }
    bool close_checked() noexcept {
        if (!f) return true;
        std::FILE* tmp = f;
        f = nullptr;
        return std::fclose(tmp) == 0;
    }
};

inline bool fail_false(const char* msg) noexcept { st_internal::set_error("%s", msg); return false; }
inline std::nullptr_t fail_null(const char* msg) noexcept { st_internal::set_error("%s", msg); return nullptr; }
inline bool valid_tag_id(int id) noexcept { return id >= ST_TAG_END && id <= ST_TAG_COMPOUND; }
inline bool is_cont(uint8_t b) noexcept { return (b & 0xC0u) == 0x80u; }

template <typename R, typename Fn>
R guard_cpp(R fallback, const char* op, Fn&& fn) noexcept {
    try { return fn(); }
    catch (const std::exception& ex) { st_internal::set_error("%s failed: %s", op, ex.what()); return fallback; }
    catch (...) { st_internal::set_error("%s failed: unknown error", op); return fallback; }
}

inline void push_3(std::vector<uint8_t>& out, uint32_t u) {
    out.push_back(static_cast<uint8_t>(0xE0u | ((u >> 12) & 0x0Fu)));
    out.push_back(static_cast<uint8_t>(0x80u | ((u >> 6) & 0x3Fu)));
    out.push_back(static_cast<uint8_t>(0x80u | (u & 0x3Fu)));
}

inline uint32_t dec_3(uint8_t b0, uint8_t b1, uint8_t b2) noexcept {
    return (static_cast<uint32_t>(b0 & 0x0Fu) << 12) |
           (static_cast<uint32_t>(b1 & 0x3Fu) << 6) | static_cast<uint32_t>(b2 & 0x3Fu);
}

struct nbt_reader {
    const uint8_t* data = nullptr;
    size_t size = 0, pos = 0;

    bool read_u8(uint8_t& out) noexcept {
        if (pos >= size) { st_internal::set_error("Unexpected end of NBT at %llu", static_cast<unsigned long long>(pos)); return false; }
        out = data[pos++]; return true;
    }
    bool read_span(size_t len, const uint8_t*& out) noexcept {
        if (len > size - pos) { st_internal::set_error("Truncated NBT at %llu", static_cast<unsigned long long>(pos)); return false; }
        out = data + pos; pos += len; return true;
    }
    bool read_string(std::string& out) {
        const uint8_t* p = nullptr;
        if (!read_span(2, p)) return false;
        const uint16_t len = st_internal::read_be16(p);
        return read_span(len, p) && st_internal::mutf8_to_utf8(p, len, out);
    }
};

std::nullptr_t fail_invalid_tag(uint8_t id) noexcept {
    if (id == 11u) st_internal::set_error("Unsupported NBT tag ID 11 (TAG_Int_Array not in Beta 1.7.3)");
    else st_internal::set_error("Unknown NBT tag ID %u", static_cast<unsigned>(id));
    return nullptr;
}

std::unique_ptr<st_nbt> read_payload(nbt_reader& r, st_nbt_type type, uint32_t depth) {
    if (depth > NBT_MAX_NESTING_DEPTH) { st_internal::set_error("NBT depth exceeds %u", NBT_MAX_NESTING_DEPTH); return nullptr; }
    std::unique_ptr<st_nbt> node(new (std::nothrow) st_nbt());
    if (!node) return fail_null("Out of memory allocating NBT tag");
    node->type = type;
    const uint8_t* p = nullptr;

    switch (type) {
    case ST_TAG_BYTE:   { uint8_t v = 0; if (!r.read_u8(v)) return nullptr; node->num.i8 = static_cast<int8_t>(v); return node; }
    case ST_TAG_SHORT:  if (!r.read_span(2, p)) return nullptr; node->num.i16 = static_cast<int16_t>(st_internal::read_be16(p)); return node;
    case ST_TAG_INT:    if (!r.read_span(4, p)) return nullptr; node->num.i32 = static_cast<int32_t>(st_internal::read_be32(p)); return node;
    case ST_TAG_LONG:   if (!r.read_span(8, p)) return nullptr; node->num.i64 = static_cast<int64_t>(st_internal::read_be64(p)); return node;
    case ST_TAG_FLOAT:  if (!r.read_span(4, p)) return nullptr; node->num.f32 = st_internal::read_be_f32(p); return node;
    case ST_TAG_DOUBLE: if (!r.read_span(8, p)) return nullptr; node->num.f64 = st_internal::read_be_f64(p); return node;
    case ST_TAG_BYTE_ARRAY: {
        if (!r.read_span(4, p)) return nullptr;
        const int32_t cnt = static_cast<int32_t>(st_internal::read_be32(p));
        if (cnt < 0) { st_internal::set_error("Negative TAG_Byte_Array length %d", cnt); return nullptr; }
        if (!r.read_span(static_cast<size_t>(cnt), p)) return nullptr;
        node->byte_array.assign(reinterpret_cast<const int8_t*>(p), reinterpret_cast<const int8_t*>(p) + cnt);
        return node;
    }
    case ST_TAG_STRING: return r.read_string(node->str) ? std::move(node) : nullptr;
    case ST_TAG_LIST: {
        uint8_t eid = 0;
        if (!r.read_u8(eid)) return nullptr;
        if (!valid_tag_id(eid)) return fail_invalid_tag(eid);
        if (!r.read_span(4, p)) return nullptr;
        const int32_t cnt = static_cast<int32_t>(st_internal::read_be32(p));
        if (cnt < 0) { st_internal::set_error("Negative TAG_List length %d", cnt); return nullptr; }
        if (cnt > 0 && eid == ST_TAG_END) return fail_null("Non-empty TAG_List has TAG_End element type");
        if (static_cast<size_t>(cnt) > r.size - r.pos) { st_internal::set_error("TAG_List length %d exceeds bytes", cnt); return nullptr; }
        node->list_elem_type = static_cast<st_nbt_type>(eid);
        node->list_items.reserve(static_cast<size_t>(cnt));
        for (int32_t i = 0; i < cnt; ++i) {
            auto item = read_payload(r, node->list_elem_type, depth + 1);
            if (!item) return nullptr;
            node->list_items.push_back(item.release());
        }
        return node;
    }
    case ST_TAG_COMPOUND:
        for (uint8_t cid = 0; r.read_u8(cid);) {
            if (cid == ST_TAG_END) return node;
            if (!valid_tag_id(cid)) return fail_invalid_tag(cid);
            std::string key;
            if (!r.read_string(key)) return nullptr;
            auto child = read_payload(r, static_cast<st_nbt_type>(cid), depth + 1);
            if (!child) return nullptr;
            node->compound_entries.emplace_back(std::move(key), nullptr);
            node->compound_entries.back().second = child.release();
        }
        return nullptr;
    default: return fail_invalid_tag(static_cast<uint8_t>(type));
    }
}

bool write_string(const std::string& utf8, std::vector<uint8_t>& out, std::vector<uint8_t>& scratch) {
    if (!st_internal::utf8_to_mutf8(utf8, scratch)) return false;
    st_internal::append_be16(out, static_cast<uint16_t>(scratch.size()));
    out.insert(out.end(), scratch.begin(), scratch.end());
    return true;
}

bool write_payload(const st_nbt* tag, std::vector<uint8_t>& out, std::vector<uint8_t>& scratch, uint32_t depth) {
    if (!tag) return fail_false("Null NBT child during serialization");
    if (depth > NBT_MAX_NESTING_DEPTH) { st_internal::set_error("NBT depth exceeds %u", NBT_MAX_NESTING_DEPTH); return false; }
    switch (tag->type) {
    case ST_TAG_BYTE:   out.push_back(static_cast<uint8_t>(tag->num.i8)); return true;
    case ST_TAG_SHORT:  st_internal::append_be16(out, static_cast<uint16_t>(tag->num.i16)); return true;
    case ST_TAG_INT:    st_internal::append_be32(out, static_cast<uint32_t>(tag->num.i32)); return true;
    case ST_TAG_LONG:   st_internal::append_be64(out, static_cast<uint64_t>(tag->num.i64)); return true;
    case ST_TAG_FLOAT:  st_internal::append_be_f32(out, tag->num.f32); return true;
    case ST_TAG_DOUBLE: st_internal::append_be_f64(out, tag->num.f64); return true;
    case ST_TAG_BYTE_ARRAY:
        if (tag->byte_array.size() > static_cast<size_t>(INT32_MAX)) return fail_false("TAG_Byte_Array exceeds int32");
        st_internal::append_be32(out, static_cast<uint32_t>(tag->byte_array.size()));
        if (!tag->byte_array.empty()) {
            const auto* b = reinterpret_cast<const uint8_t*>(tag->byte_array.data());
            out.insert(out.end(), b, b + tag->byte_array.size());
        }
        return true;
    case ST_TAG_STRING: return write_string(tag->str, out, scratch);
    case ST_TAG_LIST:
        if (!valid_tag_id(static_cast<int>(tag->list_elem_type))) return fail_false("Invalid TAG_List element type");
        if (!tag->list_items.empty() && tag->list_elem_type == ST_TAG_END) return fail_false("Non-empty TAG_List has TAG_End");
        if (tag->list_items.size() > static_cast<size_t>(INT32_MAX)) return fail_false("TAG_List exceeds int32");
        out.push_back(static_cast<uint8_t>(tag->list_elem_type));
        st_internal::append_be32(out, static_cast<uint32_t>(tag->list_items.size()));
        for (const st_nbt* item : tag->list_items) {
            if (!item || item->type != tag->list_elem_type) return fail_false("TAG_List element mismatch");
            if (!write_payload(item, out, scratch, depth + 1)) return false;
        }
        return true;
    case ST_TAG_COMPOUND:
        for (const auto& entry : tag->compound_entries) {
            const st_nbt* c = entry.second;
            if (!c || c->type <= ST_TAG_END || !valid_tag_id(static_cast<int>(c->type))) return fail_false("Invalid compound child");
            out.push_back(static_cast<uint8_t>(c->type));
            if (!write_string(entry.first, out, scratch) || !write_payload(c, out, scratch, depth + 1)) return false;
        }
        out.push_back(static_cast<uint8_t>(ST_TAG_END));
        return true;
    default: st_internal::set_error("Invalid NBT tag type %d", static_cast<int>(tag->type)); return false;
    }
}

std::unique_ptr<st_nbt> clone_node(const st_nbt* tag, uint32_t depth) {
    if (!tag) return fail_null("Cannot clone NULL NBT tag");
    if (depth > NBT_MAX_NESTING_DEPTH) { st_internal::set_error("NBT depth exceeds %u", NBT_MAX_NESTING_DEPTH); return nullptr; }
    if (tag->type <= ST_TAG_END || !valid_tag_id(static_cast<int>(tag->type))) {
        st_internal::set_error("Cannot clone invalid NBT tag %d", static_cast<int>(tag->type));
        return nullptr;
    }
    std::unique_ptr<st_nbt> copy(new (std::nothrow) st_nbt());
    if (!copy) return fail_null("Out of memory cloning NBT tag");
    copy->type = tag->type;
    copy->list_elem_type = tag->list_elem_type;
    copy->num = tag->num;
    copy->byte_array = tag->byte_array;
    copy->str = tag->str;
    if (tag->type == ST_TAG_LIST) {
        copy->list_items.reserve(tag->list_items.size());
        for (const st_nbt* item : tag->list_items) {
            auto c = clone_node(item, depth + 1);
            if (!c) return nullptr;
            copy->list_items.push_back(c.release());
        }
    } else if (tag->type == ST_TAG_COMPOUND) {
        copy->compound_entries.reserve(tag->compound_entries.size());
        for (const auto& entry : tag->compound_entries) {
            auto c = clone_node(entry.second, depth + 1);
            if (!c) return nullptr;
            copy->compound_entries.emplace_back(entry.first, nullptr);
            copy->compound_entries.back().second = c.release();
        }
    }
    return copy;
}

st_nbt* make_tag(st_nbt_type type) noexcept {
    st_nbt* t = new (std::nothrow) st_nbt();
    if (!t) return fail_null("Out of memory allocating NBT tag");
    t->type = type;
    st_internal::clear_error();
    return t;
}

} // namespace

namespace st_internal {

bool utf8_to_mutf8(const std::string& utf8, std::vector<uint8_t>& out) {
    out.clear();
    const size_t n = utf8.size();
    for (size_t i = 0; i < n;) {
        const uint8_t b0 = static_cast<uint8_t>(utf8[i]);
        if (b0 == 0x00u) { out.push_back(0xC0u); out.push_back(0x80u); ++i; }
        else if (b0 <= 0x7Fu) { out.push_back(b0); ++i; }
        else if ((b0 & 0xE0u) == 0xC0u) {
            if (i + 1 >= n) return fail_false("Truncated 2-byte UTF-8");
            const uint8_t b1 = static_cast<uint8_t>(utf8[i + 1]);
            if (!is_cont(b1) || (((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu)) < 0x80u) return fail_false("Invalid 2-byte UTF-8");
            out.push_back(b0); out.push_back(b1); i += 2;
        } else if ((b0 & 0xF0u) == 0xE0u) {
            if (i + 2 >= n) return fail_false("Truncated 3-byte UTF-8");
            const uint8_t b1 = static_cast<uint8_t>(utf8[i + 1]), b2 = static_cast<uint8_t>(utf8[i + 2]);
            if (!is_cont(b1) || !is_cont(b2)) return fail_false("Invalid 3-byte UTF-8 continuation");
            const uint32_t cp = dec_3(b0, b1, b2);
            if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return fail_false("Overlong or surrogate UTF-8");
            out.push_back(b0); out.push_back(b1); out.push_back(b2); i += 3;
        } else if ((b0 & 0xF8u) == 0xF0u) {
            if (i + 3 >= n) return fail_false("Truncated 4-byte UTF-8");
            const uint8_t b1 = static_cast<uint8_t>(utf8[i + 1]), b2 = static_cast<uint8_t>(utf8[i + 2]), b3 = static_cast<uint8_t>(utf8[i + 3]);
            if (!is_cont(b1) || !is_cont(b2) || !is_cont(b3)) return fail_false("Invalid 4-byte UTF-8 continuation");
            const uint32_t cp = (static_cast<uint32_t>(b0 & 0x07u) << 18) | (static_cast<uint32_t>(b1 & 0x3Fu) << 12) |
                                (static_cast<uint32_t>(b2 & 0x3Fu) << 6) | (b3 & 0x3Fu);
            if (cp < 0x10000u || cp > 0x10FFFFu) return fail_false("Invalid supplementary UTF-8");
            const uint32_t u = cp - 0x10000u;
            push_3(out, 0xD800u + (u >> 10)); push_3(out, 0xDC00u + (u & 0x3FFu)); i += 4;
        } else { set_error("Invalid UTF-8 byte 0x%02X", static_cast<unsigned>(b0)); return false; }
        if (out.size() > 65535u) return fail_false("MUTF-8 string exceeds 65535 bytes");
    }
    return true;
}

bool mutf8_to_utf8(const uint8_t* data, size_t len, std::string& out) {
    out.clear();
    if (len > 0 && !data) return fail_false("Null MUTF-8 buffer");
    for (size_t i = 0; i < len;) {
        const uint8_t b0 = data[i];
        if (b0 >= 0x01u && b0 <= 0x7Fu) { out.push_back(static_cast<char>(b0)); ++i; }
        else if ((b0 & 0xE0u) == 0xC0u) {
            if (i + 1 >= len) return fail_false("Truncated 2-byte MUTF-8");
            const uint8_t b1 = data[i + 1];
            if (!is_cont(b1)) return fail_false("Invalid 2-byte MUTF-8 continuation");
            if (b0 == 0xC0u && b1 == 0x80u) out.push_back('\0');
            else if ((((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu)) < 0x80u) return fail_false("Overlong 2-byte MUTF-8");
            else { out.push_back(static_cast<char>(b0)); out.push_back(static_cast<char>(b1)); }
            i += 2;
        } else if ((b0 & 0xF0u) == 0xE0u) {
            if (i + 2 >= len) return fail_false("Truncated 3-byte MUTF-8");
            const uint8_t b1 = data[i + 1], b2 = data[i + 2];
            if (!is_cont(b1) || !is_cont(b2)) return fail_false("Invalid 3-byte MUTF-8 continuation");
            const uint32_t cp = dec_3(b0, b1, b2);
            if (cp < 0x800u) return fail_false("Overlong 3-byte MUTF-8");
            if (cp >= 0xD800u && cp <= 0xDBFFu) {
                if (i + 5 >= len) return fail_false("Truncated MUTF-8 surrogate pair");
                const uint8_t b3 = data[i + 3], b4 = data[i + 4], b5 = data[i + 5];
                if ((b3 & 0xF0u) != 0xE0u || !is_cont(b4) || !is_cont(b5)) return fail_false("Invalid MUTF-8 low surrogate");
                const uint32_t lo = dec_3(b3, b4, b5);
                if (lo < 0xDC00u || lo > 0xDFFFu) return fail_false("Unpaired high surrogate in MUTF-8");
                const uint32_t f = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                const char u8[4] = { static_cast<char>(0xF0u | ((f >> 18) & 0x07u)), static_cast<char>(0x80u | ((f >> 12) & 0x3Fu)),
                                     static_cast<char>(0x80u | ((f >> 6) & 0x3Fu)), static_cast<char>(0x80u | (f & 0x3Fu)) };
                out.append(u8, 4); i += 6;
            } else if (cp >= 0xDC00u && cp <= 0xDFFFu) return fail_false("Unpaired low surrogate in MUTF-8");
            else { out.push_back(static_cast<char>(b0)); out.push_back(static_cast<char>(b1)); out.push_back(static_cast<char>(b2)); i += 3; }
        } else { set_error("Invalid MUTF-8 byte 0x%02X", static_cast<unsigned>(b0)); return false; }
    }
    return true;
}

} // namespace st_internal

extern "C" {

st_nbt* st_nbt_read(const uint8_t* data, size_t size, char** out_root_name) {
    if (out_root_name) *out_root_name = nullptr;
    return guard_cpp<st_nbt*>(nullptr, "st_nbt_read", [&]() -> st_nbt* {
        if (!data || size == 0) return fail_null("Empty or null NBT buffer");
        nbt_reader r{data, size, 0};
        uint8_t root_id = 0;
        if (!r.read_u8(root_id)) return nullptr;
        if (root_id != ST_TAG_COMPOUND) { st_internal::set_error("Root must be TAG_Compound, got %u", static_cast<unsigned>(root_id)); return nullptr; }
        std::string root_name;
        if (!r.read_string(root_name)) return nullptr;
        auto root = read_payload(r, ST_TAG_COMPOUND, 1);
        if (!root) return nullptr;
        if (out_root_name) {
            char* cstr = st_internal::alloc_cstr(root_name);
            if (!cstr) return nullptr;
            *out_root_name = cstr;
        }
        st_internal::clear_error();
        return root.release();
    });
}

uint8_t* st_nbt_write(const st_nbt* root, const char* root_name, size_t* out_size) {
    if (out_size) *out_size = 0;
    return guard_cpp<uint8_t*>(nullptr, "st_nbt_write", [&]() -> uint8_t* {
        if (!root || root->type != ST_TAG_COMPOUND) return fail_null("Root tag must be TAG_Compound");
        std::vector<uint8_t> out, scratch;
        out.push_back(static_cast<uint8_t>(ST_TAG_COMPOUND));
        if (!write_string(std::string(root_name ? root_name : ""), out, scratch)) return nullptr;
        if (!write_payload(root, out, scratch, 1)) return nullptr;
        uint8_t* res = st_internal::vector_to_owned_bytes(out, out_size);
        if (res) st_internal::clear_error();
        return res;
    });
}

st_nbt* st_nbt_read_file(const char* file_path, char** out_root_name) {
    if (out_root_name) *out_root_name = nullptr;
    return guard_cpp<st_nbt*>(nullptr, "st_nbt_read_file", [&]() -> st_nbt* {
        if (!file_path || !file_path[0]) return fail_null("Invalid NBT file path");
        file_guard fg{std::fopen(file_path, "rb")};
        if (!fg.f) { st_internal::set_error("Failed to open '%s'", file_path); return nullptr; }
        if (!st_internal::file_seek(fg.f, 0, SEEK_END)) return fail_null("Failed to seek NBT file");
        const int64_t fsize = st_internal::file_tell(fg.f);
        if (fsize <= 0 || static_cast<uint64_t>(fsize) > DEFLATE_MAX_OUTPUT_SIZE) {
            st_internal::set_error("Invalid NBT file size (%lld)", static_cast<long long>(fsize));
            return nullptr;
        }
        if (!st_internal::file_seek(fg.f, 0, SEEK_SET)) return fail_null("Failed to rewind NBT file");
        std::vector<uint8_t> raw(static_cast<size_t>(fsize));
        if (std::fread(raw.data(), 1, raw.size(), fg.f) != raw.size()) return fail_null("Failed to read NBT file");
        fg.close_checked();

        const bool gz = raw.size() >= 2 && raw[0] == 0x1Fu && raw[1] == 0x8Bu;
        const bool zl = raw.size() >= 2 && raw[0] == 0x78u && (((static_cast<uint16_t>(raw[0]) << 8) | raw[1]) % 31u == 0u);
        if (gz || zl) {
            size_t dec_sz = 0;
            bytes_guard dec{gz ? st_inflate_gzip(raw.data(), raw.size(), &dec_sz) : st_inflate_zlib(raw.data(), raw.size(), &dec_sz)};
            return dec.ptr ? st_nbt_read(dec.ptr, dec_sz, out_root_name) : nullptr;
        }
        if (raw[0] == ST_TAG_COMPOUND) return st_nbt_read(raw.data(), raw.size(), out_root_name);
        st_internal::set_error("Unrecognized NBT magic in '%s'", file_path);
        return nullptr;
    });
}

bool st_nbt_write_file(const char* file_path, const st_nbt* root, const char* root_name, st_compression comp) {
    return guard_cpp<bool>(false, "st_nbt_write_file", [&]() -> bool {
        if (!file_path || !file_path[0]) return fail_false("Invalid NBT output path");
        if (comp != ST_COMP_GZIP && comp != ST_COMP_ZLIB) return fail_false("Invalid compression mode");
        size_t nbt_sz = 0, comp_sz = 0;
        bytes_guard raw{st_nbt_write(root, root_name, &nbt_sz)};
        if (!raw.ptr) return false;
        bytes_guard cmp{(comp == ST_COMP_GZIP) ? st_deflate_gzip(raw.ptr, nbt_sz, 6, &comp_sz) : st_deflate_zlib(raw.ptr, nbt_sz, 6, &comp_sz)};
        if (!cmp.ptr) return false;
        file_guard fg{std::fopen(file_path, "wb")};
        if (!fg.f) { st_internal::set_error("Failed to open '%s' for writing", file_path); return false; }
        if (comp_sz > 0 && std::fwrite(cmp.ptr, 1, comp_sz, fg.f) != comp_sz) return fail_false("Failed to write NBT file");
        if (!fg.close_checked()) return fail_false("Failed to close NBT file");
        st_internal::clear_error();
        return true;
    });
}

void    st_nbt_destroy(st_nbt* tag) { delete tag; }
st_nbt* st_nbt_new_compound(void) { return make_tag(ST_TAG_COMPOUND); }
st_nbt* st_nbt_new_byte(int8_t v)   { st_nbt* t = make_tag(ST_TAG_BYTE);   if (t) t->num.i8  = v; return t; }
st_nbt* st_nbt_new_short(int16_t v) { st_nbt* t = make_tag(ST_TAG_SHORT);  if (t) t->num.i16 = v; return t; }
st_nbt* st_nbt_new_int(int32_t v)   { st_nbt* t = make_tag(ST_TAG_INT);    if (t) t->num.i32 = v; return t; }
st_nbt* st_nbt_new_long(int64_t v)  { st_nbt* t = make_tag(ST_TAG_LONG);   if (t) t->num.i64 = v; return t; }
st_nbt* st_nbt_new_float(float v)   { st_nbt* t = make_tag(ST_TAG_FLOAT);  if (t) t->num.f32 = v; return t; }
st_nbt* st_nbt_new_double(double v) { st_nbt* t = make_tag(ST_TAG_DOUBLE); if (t) t->num.f64 = v; return t; }

st_nbt* st_nbt_new_list(st_nbt_type elem_type) {
    if (!valid_tag_id(static_cast<int>(elem_type))) { st_internal::set_error("Invalid list element type %d", static_cast<int>(elem_type)); return nullptr; }
    st_nbt* t = make_tag(ST_TAG_LIST); if (t) t->list_elem_type = elem_type; return t;
}

st_nbt* st_nbt_new_byte_array(const int8_t* data, int32_t count) {
    if (count < 0) { st_internal::set_error("Negative byte array count %d", count); return nullptr; }
    return guard_cpp<st_nbt*>(nullptr, "st_nbt_new_byte_array", [&]() -> st_nbt* {
        std::unique_ptr<st_nbt> t(make_tag(ST_TAG_BYTE_ARRAY));
        if (t && count > 0) { if (data) t->byte_array.assign(data, data + count); else t->byte_array.assign(static_cast<size_t>(count), 0); }
        return t.release();
    });
}

st_nbt* st_nbt_new_string(const char* utf8_str) {
    if (!utf8_str) return fail_null("Null string in st_nbt_new_string");
    return guard_cpp<st_nbt*>(nullptr, "st_nbt_new_string", [&]() -> st_nbt* {
        std::unique_ptr<st_nbt> t(make_tag(ST_TAG_STRING));
        if (t) t->str = utf8_str;
        return t.release();
    });
}

st_nbt* st_nbt_clone(const st_nbt* tag) {
    return guard_cpp<st_nbt*>(nullptr, "st_nbt_clone", [&]() -> st_nbt* {
        auto copy = clone_node(tag, 1); if (copy) st_internal::clear_error(); return copy.release();
    });
}

bool st_nbt_compound_set(st_nbt* compound, const char* key, st_nbt* child) {
    if (!compound || !key || !child || compound->type != ST_TAG_COMPOUND || child == compound || child->type == ST_TAG_END)
        return fail_false("Invalid arguments to st_nbt_compound_set");
    return guard_cpp<bool>(false, "st_nbt_compound_set", [&]() -> bool {
        for (auto& e : compound->compound_entries) if (e.first == key) { delete e.second; e.second = child; return true; }
        compound->compound_entries.emplace_back(key, child); return true;
    });
}

st_nbt* st_nbt_compound_get(const st_nbt* compound, const char* key) {
    if (!compound || !key || compound->type != ST_TAG_COMPOUND) return nullptr;
    for (const auto& e : compound->compound_entries) if (e.first == key) return e.second;
    return nullptr;
}

bool st_nbt_compound_has(const st_nbt* compound, const char* key) { return st_nbt_compound_get(compound, key) != nullptr; }

bool st_nbt_compound_remove(st_nbt* compound, const char* key) {
    if (!compound || !key || compound->type != ST_TAG_COMPOUND) return false;
    for (auto it = compound->compound_entries.begin(); it != compound->compound_entries.end(); ++it)
        if (it->first == key) { delete it->second; compound->compound_entries.erase(it); return true; }
    return false;
}

size_t st_nbt_compound_count(const st_nbt* compound) { return (compound && compound->type == ST_TAG_COMPOUND) ? compound->compound_entries.size() : 0; }

st_nbt* st_nbt_compound_at(const st_nbt* compound, size_t index, const char** out_key) {
    if (out_key) *out_key = nullptr;
    if (!compound || compound->type != ST_TAG_COMPOUND || index >= compound->compound_entries.size()) return nullptr;
    if (out_key) *out_key = compound->compound_entries[index].first.c_str();
    return compound->compound_entries[index].second;
}

bool st_nbt_list_append(st_nbt* list, st_nbt* item) {
    if (!list || !item || list->type != ST_TAG_LIST || item == list || item->type == ST_TAG_END) return fail_false("Invalid arguments to st_nbt_list_append");
    if (list->list_items.empty() && list->list_elem_type == ST_TAG_END) list->list_elem_type = item->type;
    else if (item->type != list->list_elem_type) {
        st_internal::set_error("TAG_List element mismatch (%d vs %d)", static_cast<int>(list->list_elem_type), static_cast<int>(item->type));
        return false;
    }
    return guard_cpp<bool>(false, "st_nbt_list_append", [&]() -> bool { list->list_items.push_back(item); return true; });
}

size_t      st_nbt_list_count(const st_nbt* list) { return (list && list->type == ST_TAG_LIST) ? list->list_items.size() : 0; }
st_nbt*     st_nbt_list_get(const st_nbt* list, size_t index) { return (list && list->type == ST_TAG_LIST && index < list->list_items.size()) ? list->list_items[index] : nullptr; }
st_nbt_type st_nbt_list_elem_type(const st_nbt* list) { return (list && list->type == ST_TAG_LIST) ? list->list_elem_type : ST_TAG_END; }
st_nbt_type st_nbt_type_of(const st_nbt* tag) { return tag ? tag->type : ST_TAG_END; }
int8_t      st_nbt_get_byte(const st_nbt* tag, int8_t fallback)   { return (tag && tag->type == ST_TAG_BYTE)   ? tag->num.i8  : fallback; }
int16_t     st_nbt_get_short(const st_nbt* tag, int16_t fallback) { return (tag && tag->type == ST_TAG_SHORT)  ? tag->num.i16 : fallback; }
int32_t     st_nbt_get_int(const st_nbt* tag, int32_t fallback)   { return (tag && tag->type == ST_TAG_INT)    ? tag->num.i32 : fallback; }
int64_t     st_nbt_get_long(const st_nbt* tag, int64_t fallback)  { return (tag && tag->type == ST_TAG_LONG)   ? tag->num.i64 : fallback; }
float       st_nbt_get_float(const st_nbt* tag, float fallback)   { return (tag && tag->type == ST_TAG_FLOAT)  ? tag->num.f32 : fallback; }
double      st_nbt_get_double(const st_nbt* tag, double fallback) { return (tag && tag->type == ST_TAG_DOUBLE) ? tag->num.f64 : fallback; }
const char* st_nbt_get_string(const st_nbt* tag) { return (tag && tag->type == ST_TAG_STRING) ? tag->str.c_str() : nullptr; }

const int8_t* st_nbt_get_byte_array(const st_nbt* tag, int32_t* out_count) {
    if (out_count) *out_count = 0;
    if (!tag || tag->type != ST_TAG_BYTE_ARRAY) return nullptr;
    if (out_count) *out_count = static_cast<int32_t>(tag->byte_array.size());
    return tag->byte_array.empty() ? &g_empty_ro : tag->byte_array.data();
}

int8_t* st_nbt_byte_array_mut(st_nbt* tag, int32_t* out_count) {
    if (out_count) *out_count = 0;
    if (!tag || tag->type != ST_TAG_BYTE_ARRAY) return nullptr;
    if (out_count) *out_count = static_cast<int32_t>(tag->byte_array.size());
    return tag->byte_array.empty() ? &g_empty_rw : tag->byte_array.data();
}

} // extern "C"
