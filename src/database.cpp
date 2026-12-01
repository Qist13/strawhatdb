#include "database.h"

#include <cstring>
#include <iostream>
#include <stdexcept>

#include "bytes.h"

namespace {

// ---- Header page layout (page 0) ----
constexpr char MAGIC[8] = {'S', 'T', 'R', 'A', 'W', 'H', 'A', 'T'};
constexpr uint32_t FORMAT_VERSION = 4;  // v4: indexes
constexpr uint32_t V3_NO_INDEXES = 3;   // v3 files are upgraded on open

constexpr std::size_t MAGIC_OFFSET = 0;
constexpr std::size_t VERSION_OFFSET = 8;
constexpr std::size_t NUM_PAGES_OFFSET = 12;
constexpr std::size_t TABLES_PAGE_OFFSET = 16;
constexpr std::size_t COLUMNS_PAGE_OFFSET = 20;
constexpr std::size_t INDEXES_PAGE_OFFSET = 24;

constexpr page_id_t HEADER_PAGE = 0;

}  // namespace

Database::Database(const std::string& filename, std::size_t pool_size)
    : disk_(filename), pool_(disk_, pool_size) {
    std::size_t length = disk_.file_length();

    if (length == 0) {
        // Brand-new database: page 0 is the header, then the system tables.
        allocator_ = std::make_unique<PageAllocator>(1);
        system_pages_ = Catalog::bootstrap(pool_, *allocator_);
        write_header();
    } else {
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
        if (version != FORMAT_VERSION && version != V3_NO_INDEXES) {
            throw std::runtime_error("Unsupported file format version " + std::to_string(version) +
                                     " (expected " + std::to_string(FORMAT_VERSION) + ")");
        }
        uint32_t num_pages = read_u32(data + NUM_PAGES_OFFSET);
        if (num_pages == 0 || num_pages > length / PAGE_SIZE) {
            throw std::runtime_error("Corrupt database file: bad page count in header");
        }
        allocator_ = std::make_unique<PageAllocator>(num_pages);
        system_pages_.tables = read_u32(data + TABLES_PAGE_OFFSET);
        system_pages_.columns = read_u32(data + COLUMNS_PAGE_OFFSET);
        system_pages_.indexes = read_u32(data + INDEXES_PAGE_OFFSET);
        header.release();  // `data` is invalid from here on

        if (version == V3_NO_INDEXES) {
            // Upgrade in place: add the (empty) __indexes table.
            system_pages_.indexes = Catalog::create_indexes_table(pool_, *allocator_);
            write_header();
        }
    }

    catalog_ = std::make_unique<Catalog>(pool_, *allocator_, system_pages_);
}

Database::~Database() {
    if (closed_) {
        return;
    }
    // Destructors must not throw, so report and move on.
    try {
        close();
    } catch (const std::exception& e) {
        std::cerr << "Error while closing database: " << e.what() << '\n';
    }
}

void Database::write_header() {
    PageGuard header = pool_.fetch_page(HEADER_PAGE);
    char* data = header.data();
    std::memcpy(data + MAGIC_OFFSET, MAGIC, sizeof(MAGIC));
    write_u32(data + VERSION_OFFSET, FORMAT_VERSION);
    write_u32(data + NUM_PAGES_OFFSET, allocator_->num_pages());
    write_u32(data + TABLES_PAGE_OFFSET, system_pages_.tables);
    write_u32(data + COLUMNS_PAGE_OFFSET, system_pages_.columns);
    write_u32(data + INDEXES_PAGE_OFFSET, system_pages_.indexes);
    header.mark_dirty();
}

void Database::close() {
    write_header();
    pool_.flush_all();
    disk_.sync();
    closed_ = true;
}
