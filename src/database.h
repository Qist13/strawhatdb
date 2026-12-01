#pragma once

#include <cstddef>
#include <memory>
#include <string>

#include "buffer_pool.h"
#include "catalog.h"
#include "disk_manager.h"
#include "table_heap.h"

constexpr std::size_t DEFAULT_POOL_SIZE = 64;  // frames = 256 KiB of cache

// One database file: owns the disk manager, buffer pool, page allocator and
// catalog.
//
// File format (version 4):
//   page 0     header: magic, version, num_pages, first pages of the three
//              system tables
//   page 1..   slotted pages (each table is a linked list of them) and
//              B+tree pages (one tree per index)
class Database {
public:
    // Opens (or creates) the database file. Throws std::runtime_error.
    explicit Database(const std::string& filename, std::size_t pool_size = DEFAULT_POOL_SIZE);
    // Flushes if close() wasn't called.
    ~Database();

    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;

    // Writes the header and all dirty pages, then fsyncs.
    void close();

    Catalog& catalog() { return *catalog_; }

private:
    void write_header();

    // Destroyed in reverse order: catalog (whose heaps reference the pool
    // and allocator) first, disk last.
    DiskManager disk_;
    BufferPool pool_;
    std::unique_ptr<PageAllocator> allocator_;
    Catalog::SystemPages system_pages_{};
    std::unique_ptr<Catalog> catalog_;
    bool closed_ = false;
};
