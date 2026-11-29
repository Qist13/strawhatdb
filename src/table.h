#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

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

// ---- Table: rows packed into fixed-size pages ----

constexpr std::size_t PAGE_SIZE = 4096;
constexpr std::size_t TABLE_MAX_PAGES = 100;
constexpr std::size_t ROWS_PER_PAGE = PAGE_SIZE / ROW_SIZE;
constexpr std::size_t TABLE_MAX_ROWS = ROWS_PER_PAGE * TABLE_MAX_PAGES;

class Table {
public:
    std::size_t num_rows() const { return num_rows_; }
    bool is_full() const { return num_rows_ >= TABLE_MAX_ROWS; }

    // Caller must check is_full() first.
    void insert_row(const Row& row);
    // Caller must ensure row_num < num_rows().
    Row read_row(std::size_t row_num) const;

private:
    // Returns a pointer to where row `row_num` lives, allocating its page
    // on first use.
    char* row_slot(std::size_t row_num);
    const char* row_slot(std::size_t row_num) const;

    std::size_t num_rows_ = 0;
    std::array<std::unique_ptr<char[]>, TABLE_MAX_PAGES> pages_;
};
