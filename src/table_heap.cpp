#include "table_heap.h"

#include <stdexcept>
#include <string>

#include "error.h"

page_id_t PageAllocator::allocate() {
    if (num_pages_ == UINT32_MAX) {
        throw std::runtime_error("Database file is full");
    }
    return num_pages_++;
}

page_id_t TableHeap::create(BufferPool& pool, PageAllocator& allocator) {
    page_id_t page_id = allocator.allocate();
    PageGuard page = pool.fetch_page(page_id);
    SlottedPage(page.data()).init();
    page.mark_dirty();
    return page_id;
}

TableHeap::TableHeap(BufferPool& pool, PageAllocator& allocator, page_id_t first_page)
    : pool_(pool), allocator_(allocator), first_page_(first_page), last_page_(first_page) {
    if (!valid_page(first_page)) {
        throw std::runtime_error("Corrupt database: table starts at invalid page " +
                                 std::to_string(first_page));
    }

    // Find the last page. Count steps so a corrupt list with a cycle can't
    // loop forever: a list can't be longer than the whole file.
    uint32_t steps = 0;
    while (true) {
        PageGuard page = pool_.fetch_page(last_page_);
        page_id_t next = SlottedPage(page.data()).next_page();
        if (next == 0) break;
        if (!valid_page(next) || ++steps > allocator_.num_pages()) {
            throw std::runtime_error("Corrupt database: bad page list from page " +
                                     std::to_string(first_page));
        }
        last_page_ = next;
    }
}

RID TableHeap::insert(std::span<const char> record) {
    if (record.size() > SlottedPage::MAX_RECORD_SIZE) {
        throw DbError("Row too large: " + std::to_string(record.size()) + " bytes (max " +
                      std::to_string(SlottedPage::MAX_RECORD_SIZE) + ")");
    }

    // Try the last page. Simple, but it never revisits earlier pages that
    // have space from deletes; a free space map would fix that.
    {
        PageGuard page = pool_.fetch_page(last_page_);
        if (auto slot = SlottedPage(page.data()).insert(record)) {
            page.mark_dirty();
            return RID{last_page_, *slot};
        }
    }

    // Full: start a new page and link it onto the end of the list.
    page_id_t fresh = create(pool_, allocator_);
    {
        PageGuard old_last = pool_.fetch_page(last_page_);
        SlottedPage(old_last.data()).set_next_page(fresh);
        old_last.mark_dirty();
    }
    last_page_ = fresh;

    PageGuard page = pool_.fetch_page(fresh);
    auto slot = SlottedPage(page.data()).insert(record);
    if (!slot) {
        throw std::logic_error("Record did not fit in an empty page");  // can't happen
    }
    page.mark_dirty();
    return RID{fresh, *slot};
}

std::optional<std::vector<char>> TableHeap::get(RID rid) {
    if (!valid_page(rid.page_id)) {
        return std::nullopt;
    }
    PageGuard page = pool_.fetch_page(rid.page_id);
    auto bytes = SlottedPage(page.data()).get(rid.slot);
    if (!bytes) {
        return std::nullopt;
    }
    return std::vector<char>(bytes->begin(), bytes->end());
}

bool TableHeap::erase(RID rid) {
    if (!valid_page(rid.page_id)) {
        return false;
    }
    PageGuard page = pool_.fetch_page(rid.page_id);
    if (!SlottedPage(page.data()).erase(rid.slot)) {
        return false;
    }
    page.mark_dirty();
    return true;
}

std::optional<RID> TableHeap::update(RID rid, std::span<const char> record) {
    if (record.size() > SlottedPage::MAX_RECORD_SIZE) {
        throw DbError("Row too large: " + std::to_string(record.size()) + " bytes (max " +
                      std::to_string(SlottedPage::MAX_RECORD_SIZE) + ")");
    }
    if (!valid_page(rid.page_id)) return std::nullopt;
    {
        PageGuard page = pool_.fetch_page(rid.page_id);
        SlottedPage slotted(page.data());
        if (!slotted.get(rid.slot)) return std::nullopt;
        if (slotted.update(rid.slot, record)) {
            page.mark_dirty();
            return rid;  // updated in place
        }
    }
    // Doesn't fit in its page any more: move it.
    erase(rid);
    return insert(record);
}

std::optional<std::pair<RID, std::vector<char>>> TableScan::next() {
    while (page_ != 0) {
        // Re-fetch each call instead of holding a pin across calls, so an
        // idle scan doesn't tie up a buffer pool frame.
        PageGuard page = heap_.pool_.fetch_page(page_);
        SlottedPage slotted(page.data());

        while (slot_ < slotted.num_slots()) {
            slot_id_t slot = slot_++;
            if (auto bytes = slotted.get(slot)) {
                // Copy out: the page is unpinned when `page` goes away.
                return std::pair{RID{page_, slot}, std::vector<char>(bytes->begin(), bytes->end())};
            }
            // deleted slot: skip
        }
        page_ = slotted.next_page();
        slot_ = 0;
    }
    return std::nullopt;
}
