#include "row.h"

#include <stdexcept>

#include "bytes.h"

namespace {

void append_string(std::vector<char>& out, const std::string& s) {
    char len[2];
    write_u16(len, static_cast<uint16_t>(s.size()));
    out.insert(out.end(), len, len + 2);
    out.insert(out.end(), s.begin(), s.end());
}

// Reads a length-prefixed string at `pos`, advancing it. Bounds-checked,
// because the bytes come from disk and might be corrupt.
std::string read_string(std::span<const char> bytes, std::size_t& pos) {
    if (pos + 2 > bytes.size()) {
        throw std::runtime_error("Corrupt row: truncated string length");
    }
    uint16_t len = read_u16(bytes.data() + pos);
    pos += 2;
    if (pos + len > bytes.size()) {
        throw std::runtime_error("Corrupt row: string runs past end of record");
    }
    std::string s(bytes.data() + pos, len);
    pos += len;
    return s;
}

}  // namespace

std::vector<char> serialize_row(const Row& row) {
    std::vector<char> out;
    out.reserve(4 + 2 + row.username.size() + 2 + row.email.size());

    char id[4];
    write_u32(id, row.id);
    out.insert(out.end(), id, id + 4);

    append_string(out, row.username);
    append_string(out, row.email);
    return out;
}

Row deserialize_row(std::span<const char> bytes) {
    if (bytes.size() < 4) {
        throw std::runtime_error("Corrupt row: too short");
    }
    Row row;
    row.id = read_u32(bytes.data());
    std::size_t pos = 4;
    row.username = read_string(bytes, pos);
    row.email = read_string(bytes, pos);
    if (pos != bytes.size()) {
        throw std::runtime_error("Corrupt row: trailing bytes");
    }
    return row;
}
