#include "table.h"

#include <cstring>
#include <iostream>
#include <stdexcept>

#include "bytes.h"

namespace {

// ---- Header page layout (page 0) ----
constexpr char MAGIC[8] = {'S', 'T', 'R', 'A', 'W', 'H', 'A', 'T'};
constexpr uint32_t FORMAT_VERSION = 2;  // v2: slotted pages

constexpr std::size_t MAGIC_OFFSET = 0;
constexpr std::size_t VERSION_OFFSET = MAGIC_OFFSET + sizeof(MAGIC);
constexpr std::size_t NUM_DATA_PAGES_OFFSET = VERSION_OFFSET + 4;

constexpr page_id_t HEADER_PAGE = 0;
constexpr page_id_t FIRST_DATA_PAGE = 1;

}  // namespace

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
    uint32_t version = read_u32(data + VERSION_OFFSET);
    if (version != FORMAT_VERSION) {
        throw std::runtime_error("Unsupported file format version " + std::to_string(version) +
                                 " (expected " + std::to_string(FORMAT_VERSION) + ")");
    }
    num_data_pages_ = read_u32(data + NUM_DATA_PAGES_OFFSET);

    if (FIRST_DATA_PAGE + std::size_t{num_data_pages_} > length / PAGE_SIZE) {
        throw std::runtime_error("Corrupt database file: header claims more pages than exist");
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
    write_u32(data + VERSION_OFFSET, FORMAT_VERSION);
    write_u32(data + NUM_DATA_PAGES_OFFSET, num_data_pages_);
    header.mark_dirty();
}

void Table::close() {
    write_header();
    pool_.flush_all();
    disk_.sync();
    closed_ = true;
}

page_id_t Table::allocate_data_page() {
    if (num_data_pages_ == UINT32_MAX - FIRST_DATA_PAGE) {
        throw std::runtime_error("Table too large");
    }
    page_id_t page_id = FIRST_DATA_PAGE + num_data_pages_;
    PageGuard page = pool_.fetch_page(page_id);
    SlottedPage(page.data()).init();
    page.mark_dirty();
    ++num_data_pages_;
    return page_id;
}

RID Table::insert_row(const Row& row) {
    std::vector<char> bytes = serialize_row(row);
    if (bytes.size() > SlottedPage::MAX_RECORD_SIZE) {
        throw std::runtime_error("Row too large to fit in a page");
    }

    // Try the last page first. Simple, but it never revisits earlier pages
    // that have space from deletes; a free space map would fix that.
    if (num_data_pages_ > 0) {
        page_id_t last = FIRST_DATA_PAGE + num_data_pages_ - 1;
        PageGuard page = pool_.fetch_page(last);
        if (auto slot = SlottedPage(page.data()).insert(bytes)) {
            page.mark_dirty();
            return RID{last, *slot};
        }
    }

    page_id_t fresh = allocate_data_page();
    PageGuard page = pool_.fetch_page(fresh);
    auto slot = SlottedPage(page.data()).insert(bytes);
    if (!slot) {
        throw std::logic_error("Row did not fit in an empty page");  // can't happen
    }
    page.mark_dirty();
    return RID{fresh, *slot};
}

std::optional<Row> Table::get_row(RID rid) {
    if (rid.page_id < FIRST_DATA_PAGE || rid.page_id >= FIRST_DATA_PAGE + num_data_pages_) {
        return std::nullopt;
    }
    PageGuard page = pool_.fetch_page(rid.page_id);
    auto bytes = SlottedPage(page.data()).get(rid.slot);
    if (!bytes) {
        return std::nullopt;
    }
    return deserialize_row(*bytes);
}

bool Table::delete_row(RID rid) {
    if (rid.page_id < FIRST_DATA_PAGE || rid.page_id >= FIRST_DATA_PAGE + num_data_pages_) {
        return false;
    }
    PageGuard page = pool_.fetch_page(rid.page_id);
    if (!SlottedPage(page.data()).erase(rid.slot)) {
        return false;
    }
    page.mark_dirty();
    return true;
}

std::optional<std::pair<RID, Row>> TableScan::next() {
    while (page_ < FIRST_DATA_PAGE + table_.num_data_pages_) {
        // Re-fetch each call instead of holding a pin across calls, so an
        // idle scan doesn't tie up a buffer pool frame.
        PageGuard page = table_.pool_.fetch_page(page_);
        SlottedPage slotted(page.data());

        while (slot_ < slotted.num_slots()) {
            slot_id_t slot = slot_++;
            if (auto bytes = slotted.get(slot)) {
                return std::pair{RID{page_, slot}, deserialize_row(*bytes)};
            }
            // deleted slot: skip
        }
        ++page_;
        slot_ = 0;
    }
    return std::nullopt;
}
