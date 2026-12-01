#include "catalog.h"

#include <algorithm>
#include <cctype>
#include <set>
#include <stdexcept>

#include "error.h"

namespace {

const std::string TABLES_NAME = "__tables";
const std::string COLUMNS_NAME = "__columns";
const std::string INDEXES_NAME = "__indexes";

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

const Schema INDEXES_SCHEMA{{
    {"name", ColumnType::Text},
    {"table_name", ColumnType::Text},
    {"column_name", ColumnType::Text},
    {"root_page", ColumnType::Int},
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
    pages.indexes = create_indexes_table(pool, allocator);
    return pages;
}

page_id_t Catalog::create_indexes_table(BufferPool& pool, PageAllocator& allocator) {
    return TableHeap::create(pool, allocator);
}

Catalog::Catalog(BufferPool& pool, PageAllocator& allocator, SystemPages pages)
    : pool_(pool), allocator_(allocator) {
    sys_tables_ = &register_table(TABLES_NAME, TABLES_SCHEMA, pages.tables, true);
    sys_columns_ = &register_table(COLUMNS_NAME, COLUMNS_SCHEMA, pages.columns, true);
    sys_indexes_ = &register_table(INDEXES_NAME, INDEXES_SCHEMA, pages.indexes, true);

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

    // 3. Open each index (tables must already be loaded).
    TableScan index_scan(*sys_indexes_->heap);
    while (auto entry = index_scan.next()) {
        Tuple row = deserialize_tuple(INDEXES_SCHEMA, entry->second);
        const auto& name = std::get<std::string>(row[0]);
        const auto& table_name = std::get<std::string>(row[1]);
        const auto& column_name = std::get<std::string>(row[2]);
        int64_t root = std::get<int64_t>(row[3]);

        TableInfo* table = find_table(table_name);
        if (!table || table->is_system) corrupt("index " + name + " is on unknown table");
        auto column = table->schema.find(column_name);
        if (!column || table->schema.columns[*column].type != ColumnType::Int) {
            corrupt("index " + name + " is on a bad column");
        }
        if (root <= 0 || root >= allocator_.num_pages()) corrupt("bad root page for index " + name);
        if (indexes_.count(name)) corrupt("duplicate index " + name);
        register_index(name, *table, *column, static_cast<page_id_t>(root));
    }
}

IndexInfo& Catalog::register_index(const std::string& name, TableInfo& table, std::size_t column,
                                   page_id_t root) {
    auto info = std::make_unique<IndexInfo>();
    info->name = name;
    info->table = &table;
    info->column = column;
    info->tree = std::make_unique<BPlusTree>(pool_, allocator_, root);
    IndexInfo& ref = *info;
    indexes_[name] = std::move(info);
    table.indexes.push_back(&ref);
    return ref;
}

IndexInfo& Catalog::create_index(const std::string& name, const std::string& table_name,
                                 const std::string& column_name) {
    validate_identifier(name, "Index");
    if (name.rfind("__", 0) == 0) {
        throw DbError("Index names starting with __ are reserved");
    }
    if (indexes_.count(name)) {
        throw DbError("Index already exists: " + name);
    }
    TableInfo* table = find_table(table_name);
    if (!table) throw DbError("No such table: " + table_name);
    if (table->is_system) throw DbError("Can't index system table " + table_name);
    auto column = table->schema.find(column_name);
    if (!column) throw DbError("No column " + column_name + " in " + table_name);
    ColumnType type = table->schema.columns[*column].type;
    if (type != ColumnType::Int) {
        throw DbError("Only INT columns can be indexed for now (" + column_name + " is " +
                      type_name(type) + ")");
    }
    for (const IndexInfo* existing : table->indexes) {
        if (existing->column == *column) {
            throw DbError("Column " + column_name + " is already indexed by " + existing->name);
        }
    }

    // Build the tree from the rows already in the table.
    IndexInfo& index = register_index(name, *table, *column, BPlusTree::create(pool_, allocator_));
    TableScan scan(*table->heap);
    while (auto entry = scan.next()) {
        Tuple row = deserialize_tuple(table->schema, entry->second);
        index.tree->insert(IndexKey{std::get<int64_t>(row[*column]), entry->first});
    }

    sys_indexes_->heap->insert(serialize_tuple(
        INDEXES_SCHEMA,
        {name, table_name, column_name, static_cast<int64_t>(index.tree->root())}));
    return index;
}

IndexInfo* Catalog::find_index(const std::string& name) {
    auto it = indexes_.find(name);
    return it == indexes_.end() ? nullptr : it->second.get();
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
