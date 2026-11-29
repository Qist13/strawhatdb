#include "table.h"

#include <cassert>
#include <cstring>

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

char* Table::row_slot(std::size_t row_num) {
    std::size_t page_num = row_num / ROWS_PER_PAGE;
    assert(page_num < TABLE_MAX_PAGES);

    auto& page = pages_[page_num];
    if (!page) {
        // Value-initialized (zeroed) so unused bytes are deterministic.
        page = std::make_unique<char[]>(PAGE_SIZE);
    }

    std::size_t byte_offset = (row_num % ROWS_PER_PAGE) * ROW_SIZE;
    return page.get() + byte_offset;
}

const char* Table::row_slot(std::size_t row_num) const {
    std::size_t page_num = row_num / ROWS_PER_PAGE;
    assert(page_num < TABLE_MAX_PAGES && pages_[page_num]);

    std::size_t byte_offset = (row_num % ROWS_PER_PAGE) * ROW_SIZE;
    return pages_[page_num].get() + byte_offset;
}

void Table::insert_row(const Row& row) {
    assert(!is_full());
    serialize_row(row, row_slot(num_rows_));
    ++num_rows_;
}

Row Table::read_row(std::size_t row_num) const {
    assert(row_num < num_rows_);
    Row row;
    deserialize_row(row_slot(row_num), row);
    return row;
}
