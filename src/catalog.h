#pragma once

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "buffer_pool.h"
#include "schema.h"
#include "table_heap.h"
#include "tuple.h"

struct TableInfo {
    std::string name;
    Schema schema;
    std::unique_ptr<TableHeap> heap;
    bool is_system = false;  // __tables / __columns: read-only to users
};

// Knows every table: its name, its schema, and where its data lives.
//
// The catalog is itself stored in two ordinary heap tables:
//
//   __tables   (name TEXT, first_page INT)
//   __columns  (table_name TEXT, position INT, name TEXT, type INT)
//
// Their own schemas can't be looked up in the catalog (that's what we're
// trying to read!), so they're hardcoded, and their first pages are kept in
// the database header. This is the classic "bootstrapping" problem.
//
// On open, both system tables are scanned and everything is cached in memory.
class Catalog {
public:
    static constexpr std::size_t MAX_NAME_LENGTH = 64;

    struct SystemPages {
        page_id_t tables;
        page_id_t columns;
    };

    // For a brand-new database: creates the (empty) system tables.
    static SystemPages bootstrap(BufferPool& pool, PageAllocator& allocator);

    // Loads the catalog from the system tables. Throws std::runtime_error
    // if they're inconsistent.
    Catalog(BufferPool& pool, PageAllocator& allocator, SystemPages pages);

    // Validates the definition, then records it. Throws DbError.
    TableInfo& create_table(const std::string& name, const Schema& schema);

    // nullptr if there's no such table.
    TableInfo* find_table(const std::string& name);

    // User tables only, sorted by name.
    std::vector<const TableInfo*> user_tables() const;

private:
    TableInfo& register_table(const std::string& name, Schema schema, page_id_t first_page,
                              bool is_system);

    BufferPool& pool_;
    PageAllocator& allocator_;
    // unique_ptr so TableInfo& stays valid as the map grows.
    std::map<std::string, std::unique_ptr<TableInfo>> tables_;
    TableInfo* sys_tables_ = nullptr;
    TableInfo* sys_columns_ = nullptr;
};

// Checks an identifier: letters, digits, underscore; not starting with a
// digit; at most MAX_NAME_LENGTH. Throws DbError.
void validate_identifier(const std::string& name, const char* what);
