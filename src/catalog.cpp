#include "catalog.h"

#include <algorithm>
#include <cctype>
#include <set>
#include <stdexcept>

#include "error.h"

namespace {

const std::string TABLES_NAME = "__tables";
const std::string COLUMNS_NAME = "__columns";

// The hardcoded schemas of the system tables.
const Schema TABLES_SCHEMA{{
    {"name", ColumnType::Text},
    {"first_page", ColumnType::Int},
}};

const Schema COLUMNS_SCHEMA{{
    {"table_name", ColumnType::Text},
    {"position", ColumnType::Int},
    {"name", ColumnType::Text},
    {"type", ColumnType::Int},
}};

[[noreturn]] void corrupt(const std::string& why) {
    throw std::runtime_error("Corrupt catalog: " + why);
}

}  // namespace

void validate_identifier(const std::string& name, const char* what) {
    if (name.empty()) {
        throw DbError(std::string("Empty ") + what + " name");
    }
    if (name.size() > Catalog::MAX_NAME_LENGTH) {
        throw DbError(std::string(what) + " name too long: " + name);
    }
    if (std::isdigit(static_cast<unsigned char>(name[0]))) {
        throw DbError(std::string(what) + " name can't start with a digit: " + name);
    }
    for (char c : name) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_') {
            throw DbError(std::string("Invalid character in ") + what + " name: " + name);
        }
    }
}

Catalog::SystemPages Catalog::bootstrap(BufferPool& pool, PageAllocator& allocator) {
    SystemPages pages;
    pages.tables = TableHeap::create(pool, allocator);
    pages.columns = TableHeap::create(pool, allocator);
    return pages;
}

Catalog::Catalog(BufferPool& pool, PageAllocator& allocator, SystemPages pages)
    : pool_(pool), allocator_(allocator) {
    sys_tables_ = &register_table(TABLES_NAME, TABLES_SCHEMA, pages.tables, true);
    sys_columns_ = &register_table(COLUMNS_NAME, COLUMNS_SCHEMA, pages.columns, true);

    // 1. Gather every column, grouped by table: table -> (position -> column).
    std::map<std::string, std::map<int64_t, Column>> columns_by_table;
    TableScan column_scan(*sys_columns_->heap);
    while (auto entry = column_scan.next()) {
        Tuple row = deserialize_tuple(COLUMNS_SCHEMA, entry->second);
        const auto& table = std::get<std::string>(row[0]);
        int64_t position = std::get<int64_t>(row[1]);
        auto type = type_from_code(std::get<int64_t>(row[3]));
        if (!type) {
            corrupt("unknown type code in table " + table);
        }
        auto [_, inserted] = columns_by_table[table].emplace(
            position, Column{std::get<std::string>(row[2]), *type});
        if (!inserted) {
            corrupt("duplicate column position in table " + table);
        }
    }

    // 2. For each table, build its schema and open its heap.
    TableScan table_scan(*sys_tables_->heap);
    while (auto entry = table_scan.next()) {
        Tuple row = deserialize_tuple(TABLES_SCHEMA, entry->second);
        const auto& name = std::get<std::string>(row[0]);
        int64_t first_page = std::get<int64_t>(row[1]);

        auto it = columns_by_table.find(name);
        if (it == columns_by_table.end()) {
            corrupt("table " + name + " has no columns");
        }
        Schema schema;
        int64_t expected = 0;
        for (auto& [position, column] : it->second) {  // std::map: sorted by position
            if (position != expected++) {
                corrupt("gap in column positions of table " + name);
            }
            schema.columns.push_back(std::move(column));
        }
        if (first_page <= 0 || first_page > UINT32_MAX) {
            corrupt("bad first page for table " + name);
        }
        if (tables_.count(name)) {
            corrupt("duplicate table " + name);
        }
        register_table(name, std::move(schema), static_cast<page_id_t>(first_page), false);
    }
}

TableInfo& Catalog::register_table(const std::string& name, Schema schema, page_id_t first_page,
                                   bool is_system) {
    auto info = std::make_unique<TableInfo>();
    info->name = name;
    info->schema = std::move(schema);
    info->heap = std::make_unique<TableHeap>(pool_, allocator_, first_page);
    info->is_system = is_system;
    TableInfo& ref = *info;
    tables_[name] = std::move(info);
    return ref;
}

TableInfo& Catalog::create_table(const std::string& name, const Schema& schema) {
    // Validate everything before writing anything, so a bad definition
    // can't leave the catalog half-updated.
    validate_identifier(name, "Table");
    if (name.rfind("__", 0) == 0) {
        throw DbError("Table names starting with __ are reserved");
    }
    if (tables_.count(name)) {
        throw DbError("Table already exists: " + name);
    }
    if (schema.columns.empty()) {
        throw DbError("A table needs at least one column");
    }
    std::set<std::string> seen;
    for (const Column& column : schema.columns) {
        validate_identifier(column.name, "Column");
        if (!seen.insert(column.name).second) {
            throw DbError("Duplicate column name: " + column.name);
        }
    }

    page_id_t first_page = TableHeap::create(pool_, allocator_);

    sys_tables_->heap->insert(
        serialize_tuple(TABLES_SCHEMA, {name, static_cast<int64_t>(first_page)}));
    for (std::size_t i = 0; i < schema.columns.size(); ++i) {
        const Column& column = schema.columns[i];
        sys_columns_->heap->insert(serialize_tuple(
            COLUMNS_SCHEMA, {name, static_cast<int64_t>(i), column.name,
                             static_cast<int64_t>(column.type)}));
    }

    return register_table(name, schema, first_page, false);
}

TableInfo* Catalog::find_table(const std::string& name) {
    auto it = tables_.find(name);
    return it == tables_.end() ? nullptr : it->second.get();
}

std::vector<const TableInfo*> Catalog::user_tables() const {
    std::vector<const TableInfo*> result;
    for (const auto& [name, info] : tables_) {
        if (!info->is_system) result.push_back(info.get());
    }
    return result;
}
