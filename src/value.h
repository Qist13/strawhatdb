#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <variant>

// Column types. The numeric codes are stored on disk in __columns, so
// never renumber them.
enum class ColumnType : uint8_t {
    Int = 1,   // 64-bit signed integer
    Text = 2,  // variable-length string
    Bool = 3,
};

// One value in a row. The variant's active member must match the column's
// type. (No NULL yet: that needs a null bitmap in the row encoding.)
using Value = std::variant<int64_t, std::string, bool>;

ColumnType type_of(const Value& value);

// "int", "text", "bool"
std::string type_name(ColumnType type);
std::optional<ColumnType> parse_type(const std::string& name);
// From the on-disk code; nullopt if unknown.
std::optional<ColumnType> type_from_code(int64_t code);

// Converts user text to a value of the given type. Throws DbError.
Value parse_value(const std::string& text, ColumnType type);

std::string value_to_string(const Value& value);
