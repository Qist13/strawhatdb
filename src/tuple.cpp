#include "tuple.h"

#include <cstring>
#include <stdexcept>

#include "bytes.h"
#include "error.h"

std::vector<char> serialize_tuple(const Schema& schema, const Tuple& tuple) {
    if (tuple.size() != schema.columns.size()) {
        throw DbError("Expected " + std::to_string(schema.columns.size()) + " values, got " +
                      std::to_string(tuple.size()));
    }

    std::vector<char> out;
    for (std::size_t i = 0; i < tuple.size(); ++i) {
        const Column& column = schema.columns[i];
        const Value& value = tuple[i];
        if (type_of(value) != column.type) {
            throw DbError("Column '" + column.name + "' expects " + type_name(column.type) +
                          ", got " + type_name(type_of(value)));
        }

        switch (column.type) {
            case ColumnType::Int: {
                char buf[8];
                int64_t v = std::get<int64_t>(value);
                std::memcpy(buf, &v, 8);
                out.insert(out.end(), buf, buf + 8);
                break;
            }
            case ColumnType::Bool:
                out.push_back(std::get<bool>(value) ? 1 : 0);
                break;
            case ColumnType::Text: {
                const std::string& s = std::get<std::string>(value);
                if (s.size() > UINT16_MAX) {
                    throw DbError("Text too long in column '" + column.name + "'");
                }
                char len[2];
                write_u16(len, static_cast<uint16_t>(s.size()));
                out.insert(out.end(), len, len + 2);
                out.insert(out.end(), s.begin(), s.end());
                break;
            }
        }
    }
    return out;
}

Tuple deserialize_tuple(const Schema& schema, std::span<const char> bytes) {
    Tuple tuple;
    tuple.reserve(schema.columns.size());
    std::size_t pos = 0;

    // Bounds-check everything: these bytes came from disk.
    auto need = [&](std::size_t n) {
        if (pos + n > bytes.size()) {
            throw std::runtime_error("Corrupt row: truncated");
        }
    };

    for (const Column& column : schema.columns) {
        switch (column.type) {
            case ColumnType::Int: {
                need(8);
                int64_t v;
                std::memcpy(&v, bytes.data() + pos, 8);
                pos += 8;
                tuple.emplace_back(v);
                break;
            }
            case ColumnType::Bool:
                need(1);
                tuple.emplace_back(bytes[pos] != 0);
                pos += 1;
                break;
            case ColumnType::Text: {
                need(2);
                uint16_t len = read_u16(bytes.data() + pos);
                pos += 2;
                need(len);
                tuple.emplace_back(std::string(bytes.data() + pos, len));
                pos += len;
                break;
            }
        }
    }
    if (pos != bytes.size()) {
        throw std::runtime_error("Corrupt row: trailing bytes");
    }
    return tuple;
}
