#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "value.h"

struct Column {
    std::string name;
    ColumnType type;

    bool operator==(const Column&) const = default;
};

struct Schema {
    std::vector<Column> columns;

    std::optional<std::size_t> find(const std::string& name) const {
        for (std::size_t i = 0; i < columns.size(); ++i) {
            if (columns[i].name == name) return i;
        }
        return std::nullopt;
    }

    bool operator==(const Schema&) const = default;
};
