#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "buffer_pool.h"
#include "disk_manager.h"

// ---- Row: the hardcoded schema (id, username, email) ----

constexpr std::size_t COLUMN_USERNAME_SIZE = 32;
constexpr std::size_t COLUMN_EMAIL_SIZE = 255;

struct Row {
    uint32_t id = 0;
    char username[COLUMN_USERNAME_SIZE + 1] = {};  // +1 for '\0'
    char email[COLUMN_EMAIL_SIZE + 1] = {};
};

// On-disk/in-page layout of a row. We place each field at an explicit
// offset instead of memcpy'ing the whole struct, because the compiler is
// free to insert padding between struct fields.
constexpr std::size_t ID_SIZE = sizeof(Row::id);
constexpr std::size_t USERNAME_SIZE = sizeof(Row::username);
constexpr std::size_t EMAIL_SIZE = sizeof(Row::email);

constexpr std::size_t ID_OFFSET = 0;
constexpr std::size_t USERNAME_OFFSET = ID_OFFSET + ID_SIZE;
constexpr std::size_t EMAIL_OFFSET = USERNAME_OFFSET + USERNAME_SIZE;
constexpr std::size_t ROW_SIZE = EMAIL_OFFSET + EMAIL_SIZE;

void serialize_row(const Row& source, char* destination);
void deserialize_row(const char* source, Row& destination);

// ---- Table: rows packed into fixed-size pages, backed by a file ----

constexpr std::size_t ROWS_PER_PAGE = PAGE_SIZE / ROW_SIZE;
constexpr std::size_t DEFAULT_POOL_SIZE = 64;  // frames = 256 KiB of cache

// File format:
//   page 0      header: magic, format version, row count
//   page 1..N   rows, ROWS_PER_PAGE per page, in insertion order
// Every page is a full PAGE_SIZE bytes, so the file length is always a
// multiple of PAGE_SIZE.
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

    uint64_t num_rows() const { return num_rows_; }

    void insert_row(const Row& row);
    // Caller must ensure row_num < num_rows().
    Row read_row(uint64_t row_num);

private:
    void write_header();

    // Declaration order matters: members are destroyed in reverse, so the
    // pool (which references disk_) goes away before disk_ does.
    DiskManager disk_;
    BufferPool pool_;
    uint64_t num_rows_ = 0;
    bool closed_ = false;
};
