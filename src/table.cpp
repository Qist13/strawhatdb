#include "table.h"

#include <cassert>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace {

// ---- Header page layout (page 0) ----
constexpr char MAGIC[8] = {'S', 'T', 'R', 'A', 'W', 'H', 'A', 'T'};
constexpr uint32_t FORMAT_VERSION = 1;

constexpr std::size_t MAGIC_OFFSET = 0;
constexpr std::size_t VERSION_OFFSET = MAGIC_OFFSET + sizeof(MAGIC);
constexpr std::size_t NUM_ROWS_OFFSET = VERSION_OFFSET + sizeof(FORMAT_VERSION);

constexpr page_id_t HEADER_PAGE = 0;
constexpr page_id_t FIRST_DATA_PAGE = 1;

page_id_t page_for_row(uint64_t row_num) {
    uint64_t page = FIRST_DATA_PAGE + row_num / ROWS_PER_PAGE;
    if (page > UINT32_MAX) {
        throw std::runtime_error("Table too large");
    }
    return static_cast<page_id_t>(page);
}

std::size_t offset_in_page(uint64_t row_num) {
    return static_cast<std::size_t>(row_num % ROWS_PER_PAGE) * ROW_SIZE;
}

}  // namespace

void serialize_row(const Row& source, char* destination) {
    std::memcpy(destination + ID_OFFSET, &source.id, ID_SIZE);
    std::memcpy(destination + USERNAME_OFFSET, source.username, USERNAME_SIZE);
    std::memcpy(destination + EMAIL_OFFSET, source.email, EMAIL_SIZE);
}

void deserialize_row(const char* source, Row& destination) {
    std::memcpy(&destination.id, source + ID_OFFSET, ID_SIZE);
    std::memcpy(destination.username, source + USERNAME_OFFSET, USERNAME_SIZE);
    std::memcpy(destination.email, source + EMAIL_OFFSET, EMAIL_SIZE);
}

Table::Table(const std::string& filename, std::size_t pool_size)
    : disk_(filename), pool_(disk_, pool_size) {
    std::size_t length = disk_.file_length();

    if (length == 0) {
        // Brand-new database: write a header so the file is valid even if
        // we never insert anything.
        write_header();
        return;
    }

    if (length % PAGE_SIZE != 0) {
        throw std::runtime_error("Corrupt database file: length " + std::to_string(length) +
                                 " is not a multiple of the page size");
    }

    PageGuard header = pool_.fetch_page(HEADER_PAGE);
    const char* data = header.data();

    if (std::memcmp(data + MAGIC_OFFSET, MAGIC, sizeof(MAGIC)) != 0) {
        throw std::runtime_error("Not a strawhatdb file (bad magic number)");
    }
    uint32_t version = 0;
    std::memcpy(&version, data + VERSION_OFFSET, sizeof(version));
    if (version != FORMAT_VERSION) {
        throw std::runtime_error("Unsupported file format version " + std::to_string(version));
    }
    std::memcpy(&num_rows_, data + NUM_ROWS_OFFSET, sizeof(num_rows_));

    // Sanity check: every row must fit inside the file.
    if (num_rows_ > 0) {
        std::size_t pages_needed = page_for_row(num_rows_ - 1) + 1;
        if (pages_needed > length / PAGE_SIZE) {
            throw std::runtime_error("Corrupt database file: header claims more rows than fit");
        }
    }
}

Table::~Table() {
    if (closed_) {
        return;
    }
    // Destructors must not throw, so report and move on.
    try {
        close();
    } catch (const std::exception& e) {
        std::cerr << "Error while closing table: " << e.what() << '\n';
    }
}

void Table::write_header() {
    PageGuard header = pool_.fetch_page(HEADER_PAGE);
    char* data = header.data();
    std::memcpy(data + MAGIC_OFFSET, MAGIC, sizeof(MAGIC));
    std::memcpy(data + VERSION_OFFSET, &FORMAT_VERSION, sizeof(FORMAT_VERSION));
    std::memcpy(data + NUM_ROWS_OFFSET, &num_rows_, sizeof(num_rows_));
    header.mark_dirty();
}

void Table::close() {
    write_header();
    pool_.flush_all();
    disk_.sync();
    closed_ = true;
}

void Table::insert_row(const Row& row) {
    PageGuard page = pool_.fetch_page(page_for_row(num_rows_));
    serialize_row(row, page.data() + offset_in_page(num_rows_));
    page.mark_dirty();
    ++num_rows_;
}

Row Table::read_row(uint64_t row_num) {
    assert(row_num < num_rows_);
    PageGuard page = pool_.fetch_page(page_for_row(row_num));
    Row row;
    deserialize_row(page.data() + offset_in_page(row_num), row);
    return row;
}
