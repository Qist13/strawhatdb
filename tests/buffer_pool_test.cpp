// Unit tests for BufferPool. Plain asserts, no framework: each test either
// returns normally or aborts with the failing line.
#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>

#include "buffer_pool.h"
#include "disk_manager.h"

namespace {

std::string temp_db_path(const char* name) {
    std::string path = std::string("/tmp/strawhatdb_test_") + name + ".db";
    std::remove(path.c_str());
    return path;
}

// Writes a recognizable pattern so we can tell pages apart.
void stamp(char* page, page_id_t id) {
    std::memset(page, static_cast<int>('A' + id % 26), PAGE_SIZE);
    std::memcpy(page, &id, sizeof(id));
}

bool has_stamp(const char* page, page_id_t id) {
    page_id_t stored = 0;
    std::memcpy(&stored, page, sizeof(stored));
    return stored == id && page[PAGE_SIZE - 1] == static_cast<char>('A' + id % 26);
}

// More pages than frames: dirty pages must be written back on eviction and
// read back correctly later.
void test_eviction_writes_back_dirty_pages() {
    auto path = temp_db_path("evict");
    DiskManager disk(path);
    BufferPool pool(disk, 3);

    for (page_id_t id = 0; id < 10; ++id) {
        PageGuard page = pool.fetch_page(id);
        stamp(page.data(), id);
        page.mark_dirty();
    }
    for (page_id_t id = 0; id < 10; ++id) {
        PageGuard page = pool.fetch_page(id);
        assert(has_stamp(page.data(), id));
    }
}

// A pinned page must never be evicted; with every frame pinned, fetching
// another page has to fail rather than steal one.
void test_pinned_pages_are_not_evicted() {
    auto path = temp_db_path("pinned");
    DiskManager disk(path);
    BufferPool pool(disk, 2);

    PageGuard a = pool.fetch_page(0);
    PageGuard b = pool.fetch_page(1);

    bool threw = false;
    try {
        pool.fetch_page(2);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    assert(threw);
    assert(pool.is_cached(0) && pool.is_cached(1));

    // After releasing one pin, there's room again.
    b.release();
    PageGuard c = pool.fetch_page(2);
    assert(pool.is_cached(0) && pool.is_cached(2) && !pool.is_cached(1));
}

// The victim is the least recently *used* page, not the oldest loaded one.
void test_lru_order() {
    auto path = temp_db_path("lru");
    DiskManager disk(path);
    BufferPool pool(disk, 2);

    pool.fetch_page(0);  // guards are temporaries: unpinned immediately
    pool.fetch_page(1);
    pool.fetch_page(0);  // touch 0 again -> 1 is now least recently used
    pool.fetch_page(2);  // must evict 1

    assert(pool.is_cached(0));
    assert(!pool.is_cached(1));
    assert(pool.is_cached(2));
}

// Fetching the same page twice gives the same memory, and both pins count.
void test_same_page_pinned_twice() {
    auto path = temp_db_path("twice");
    DiskManager disk(path);
    BufferPool pool(disk, 1);

    PageGuard first = pool.fetch_page(5);
    PageGuard second = pool.fetch_page(5);
    assert(first.data() == second.data());

    first.release();
    // Still pinned by `second`, so the only frame can't be reused.
    bool threw = false;
    try {
        pool.fetch_page(6);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    assert(threw);
}

// Moving a guard transfers the pin; it must not unpin twice.
void test_guard_move() {
    auto path = temp_db_path("move");
    DiskManager disk(path);
    BufferPool pool(disk, 1);

    PageGuard a = pool.fetch_page(0);
    PageGuard b = std::move(a);
    assert(a.data() == nullptr);
    assert(b.data() != nullptr);
    b.release();
    pool.fetch_page(1);  // works only if exactly one unpin happened
    assert(!pool.is_cached(0));
}

// flush_all + a fresh pool on the same file sees the data.
void test_flush_persists() {
    auto path = temp_db_path("persist");
    {
        DiskManager disk(path);
        BufferPool pool(disk, 4);
        for (page_id_t id = 0; id < 4; ++id) {
            PageGuard page = pool.fetch_page(id);
            stamp(page.data(), id);
            page.mark_dirty();
        }
        pool.flush_all();
    }
    DiskManager disk(path);
    assert(disk.file_length() == 4 * PAGE_SIZE);
    BufferPool pool(disk, 4);
    for (page_id_t id = 0; id < 4; ++id) {
        assert(has_stamp(pool.fetch_page(id).data(), id));
    }
}

// A reused frame must not leak the previous page's bytes into a new page.
void test_new_page_reads_as_zero_in_reused_frame() {
    auto path = temp_db_path("zero");
    DiskManager disk(path);
    BufferPool pool(disk, 1);

    {
        PageGuard page = pool.fetch_page(0);
        std::memset(page.data(), 0x7F, PAGE_SIZE);  // not marked dirty
    }
    PageGuard fresh = pool.fetch_page(1);  // reuses the frame; past EOF
    for (std::size_t i = 0; i < PAGE_SIZE; ++i) {
        assert(fresh.data()[i] == 0);
    }
}

}  // namespace

int main() {
    test_eviction_writes_back_dirty_pages();
    test_pinned_pages_are_not_evicted();
    test_lru_order();
    test_same_page_pinned_twice();
    test_guard_move();
    test_flush_persists();
    test_new_page_reads_as_zero_in_reused_frame();
    std::cout << "All buffer pool tests passed\n";
    return 0;
}
