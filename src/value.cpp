#include "value.h"

#include <charconv>

#include "error.h"

ColumnType type_of(const Value& value) {
    // The variant's index lines up with the order of its alternatives.
    switch (value.index()) {
        case 0: return ColumnType::Int;
        case 1: return ColumnType::Text;
        default: return ColumnType::Bool;
    }
}

std::string type_name(ColumnType type) {
    switch (type) {
        case ColumnType::Int: return "int";
        case ColumnType::Text: return "text";
        case ColumnType::Bool: return "bool";
    }
    return "?";
}

std::optional<ColumnType> parse_type(const std::string& name) {
    if (name == "int") return ColumnType::Int;
    if (name == "text") return ColumnType::Text;
    if (name == "bool") return ColumnType::Bool;
    return std::nullopt;
}

std::optional<ColumnType> type_from_code(int64_t code) {
    switch (code) {
        case 1: return ColumnType::Int;
        case 2: return ColumnType::Text;
        case 3: return ColumnType::Bool;
        default: return std::nullopt;
    }
}

Value parse_value(const std::string& text, ColumnType type) {
    switch (type) {
        case ColumnType::Int: {
            int64_t v = 0;
            const char* first = text.data();
            const char* last = first + text.size();
            auto [ptr, ec] = std::from_chars(first, last, v);
            if (ec == std::errc::result_out_of_range) {
                throw DbError("Integer out of range: " + text);
            }
            if (ec != std::errc() || ptr != last) {
                throw DbError("Not an integer: " + text);
            }
            return v;
        }
        case ColumnType::Text:
            return text;
        case ColumnType::Bool:
            if (text == "true") return true;
            if (text == "false") return false;
            throw DbError("Not a bool (use true or false): " + text);
    }
    throw DbError("Unknown column type");
}

std::string value_to_string(const Value& value) {
    switch (type_of(value)) {
        case ColumnType::Int: return std::to_string(std::get<int64_t>(value));
        case ColumnType::Text: return std::get<std::string>(value);
        case ColumnType::Bool: return std::get<bool>(value) ? "true" : "false";
    }
    return "?";
}
