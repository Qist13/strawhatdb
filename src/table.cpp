#include "table.h"

#include <cassert>
#include <cstring>
#include <iostream>
#include <stdexcept>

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

Table::Table(const std::string& filename) : pager_(filename) {
    // Reverse of the write rule in close(): full pages, then a partial one.
    std::size_t length = pager_.file_length();
    std::size_t full_pages = length / PAGE_SIZE;
    std::size_t leftover_bytes = length % PAGE_SIZE;

    if (leftover_bytes % ROW_SIZE != 0) {
        throw std::runtime_error("Corrupt database file: length " + std::to_string(length) +
                                 " is not a whole number of rows");
    }
    num_rows_ = full_pages * ROWS_PER_PAGE + leftover_bytes / ROW_SIZE;

    if (num_rows_ > TABLE_MAX_ROWS) {
        throw std::runtime_error("Corrupt database file: too many rows");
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

void Table::close() {
    std::size_t full_pages = num_rows_ / ROWS_PER_PAGE;
    for (std::size_t i = 0; i < full_pages; ++i) {
        pager_.flush(i, PAGE_SIZE);
    }

    // The last page may be only partly filled: write just its rows.
    std::size_t leftover_rows = num_rows_ % ROWS_PER_PAGE;
    if (leftover_rows > 0) {
        pager_.flush(full_pages, leftover_rows * ROW_SIZE);
    }

    pager_.sync();
    closed_ = true;
}

char* Table::row_slot(std::size_t row_num) {
    std::size_t page_num = row_num / ROWS_PER_PAGE;
    char* page = pager_.get_page(page_num);
    std::size_t byte_offset = (row_num % ROWS_PER_PAGE) * ROW_SIZE;
    return page + byte_offset;
}

void Table::insert_row(const Row& row) {
    assert(!is_full());
    serialize_row(row, row_slot(num_rows_));
    ++num_rows_;
}

Row Table::read_row(std::size_t row_num) {
    assert(row_num < num_rows_);
    Row row;
    deserialize_row(row_slot(row_num), row);
    return row;
}
