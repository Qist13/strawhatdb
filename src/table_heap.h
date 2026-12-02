#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "buffer_pool.h"
#include "disk_manager.h"
#include "slotted_page.h"

// Hands out new page numbers for the whole file. The count is persisted in
// the database header. (Pages are never freed yet; that needs a free list.)
class PageAllocator {
public:
    explicit PageAllocator(uint32_t num_pages) : num_pages_(num_pages) {}

    // Returns a page number past the end of everything allocated so far.
    page_id_t allocate();
    uint32_t num_pages() const { return num_pages_; }

private:
    uint32_t num_pages_;
};

// Record ID: the physical address of a record. Stays valid until the
// record is deleted (compaction moves bytes but never renumbers slots).
struct RID {
    page_id_t page_id = 0;
    slot_id_t slot = 0;

    bool operator==(const RID&) const = default;
};

// A heap file: an unordered bag of byte records stored in a linked list of
// slotted pages. Knows nothing about schemas; records are just bytes.
//
// Since many tables share one file, a table's pages aren't contiguous:
// each page's next_page points to the next page of the same table.
class TableHeap {
public:
    // Allocates and formats the first page of a new, empty heap.
    static page_id_t create(BufferPool& pool, PageAllocator& allocator);

    // Opens an existing heap. Walks the page list once to find the end.
    TableHeap(BufferPool& pool, PageAllocator& allocator, page_id_t first_page);

    TableHeap(const TableHeap&) = delete;
    TableHeap& operator=(const TableHeap&) = delete;

    // Throws DbError if the record can't fit in a page.
    RID insert(std::span<const char> record);
    // Copies the record out. nullopt if there's no live record at rid.
    // (rid must belong to this heap; that isn't checked.)
    std::optional<std::vector<char>> get(RID rid);
    // Returns false if there was no live record at rid.
    bool erase(RID rid);
    // Replaces the record at rid. If the new version still fits in its
    // page it stays put and keeps its RID; otherwise it moves to wherever
    // insert() puts it. Returns the record's RID afterwards, or nullopt if
    // there was no live record at rid. Throws DbError if it's too large.
    std::optional<RID> update(RID rid, std::span<const char> record);

    page_id_t first_page() const { return first_page_; }

private:
    friend class TableScan;

    bool valid_page(page_id_t page_id) const {
        return page_id != 0 && page_id < allocator_.num_pages();
    }

    BufferPool& pool_;
    PageAllocator& allocator_;
    page_id_t first_page_;
    page_id_t last_page_;
};

// Walks every live record in a heap, following the page list.
//
// Deleting records during a scan is fine (they become tombstones and the
// scan skips them). Inserting during a scan may or may not show the new
// records.
class TableScan {
public:
    explicit TableScan(TableHeap& heap) : heap_(heap), page_(heap.first_page_) {}

    // Returns the next record and its RID, or nullopt when finished.
    std::optional<std::pair<RID, std::vector<char>>> next();

private:
    TableHeap& heap_;
    page_id_t page_;  // 0 = finished
    slot_id_t slot_ = 0;
};
