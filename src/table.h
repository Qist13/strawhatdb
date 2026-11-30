#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include "buffer_pool.h"
#include "disk_manager.h"
#include "row.h"
#include "slotted_page.h"

// Record ID: the physical address of a row. Stays valid until the row is
// deleted (compaction moves bytes but never renumbers slots).
struct RID {
    page_id_t page_id = 0;
    slot_id_t slot = 0;

    bool operator==(const RID&) const = default;
};

constexpr std::size_t DEFAULT_POOL_SIZE = 64;  // frames = 256 KiB of cache

// A heap file: an unordered collection of rows stored in slotted pages.
//
// File format:
//   page 0      header: magic, format version, number of data pages
//   page 1..N   slotted pages holding rows
// Every page is a full PAGE_SIZE bytes.
class Table {
public:
    // Opens (or creates) the database file. Throws std::runtime_error.
    explicit Table(const std::string& filename, std::size_t pool_size = DEFAULT_POOL_SIZE);
    // Flushes if close() wasn't called.
    ~Table();

    Table(const Table&) = delete;
    Table& operator=(const Table&) = delete;

    // Writes the header and all dirty pages, then fsyncs.
    // Throws std::runtime_error.
    void close();

    RID insert_row(const Row& row);
    // nullopt if there's no live row at that RID.
    std::optional<Row> get_row(RID rid);
    // Returns false if there was no live row at that RID.
    bool delete_row(RID rid);

    uint32_t num_data_pages() const { return num_data_pages_; }

private:
    friend class TableScan;

    void write_header();
    page_id_t allocate_data_page();

    // Declaration order matters: members are destroyed in reverse, so the
    // pool (which references disk_) goes away before disk_ does.
    DiskManager disk_;
    BufferPool pool_;
    uint32_t num_data_pages_ = 0;
    bool closed_ = false;
};

// Walks every live row in the table, page by page, slot by slot.
// The first operator of the executor: SELECT is "scan and print".
//
// Deleting rows during a scan is fine (they become tombstones and the
// scan skips them). Inserting during a scan may or may not show the new rows.
class TableScan {
public:
    explicit TableScan(Table& table) : table_(table) {}

    // Returns the next row and its RID, or nullopt when finished.
    std::optional<std::pair<RID, Row>> next();

private:
    Table& table_;
    page_id_t page_ = 1;  // FIRST_DATA_PAGE
    slot_id_t slot_ = 0;
};
