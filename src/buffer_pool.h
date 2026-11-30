#pragma once

#include <cstddef>
#include <list>
#include <memory>
#include <unordered_map>
#include <vector>

#include "disk_manager.h"

class BufferPool;

// RAII handle to a pinned page. While a PageGuard exists, its page stays in
// memory and can't be evicted. When the guard is destroyed, the page is
// unpinned (and marked dirty if you called mark_dirty()).
//
// Move-only: exactly one guard is responsible for each pin.
class PageGuard {
public:
    PageGuard() = default;
    ~PageGuard();

    PageGuard(PageGuard&& other) noexcept;
    PageGuard& operator=(PageGuard&& other) noexcept;
    PageGuard(const PageGuard&) = delete;
    PageGuard& operator=(const PageGuard&) = delete;

    char* data() const { return data_; }

    // Call after modifying the page so it gets written back before eviction.
    void mark_dirty() { dirty_ = true; }

    // Unpin now instead of waiting for the destructor.
    void release();

private:
    friend class BufferPool;
    PageGuard(BufferPool* pool, std::size_t frame, char* data)
        : pool_(pool), frame_(frame), data_(data) {}

    BufferPool* pool_ = nullptr;
    std::size_t frame_ = 0;
    char* data_ = nullptr;
    bool dirty_ = false;
};

// A fixed number of in-memory frames that cache pages of the file.
//
// fetch_page() returns a pinned page, reading it from disk on a miss. If
// every frame is occupied, the least recently used *unpinned* page is
// evicted (written back first if dirty). If every frame is pinned, fetching
// a new page fails.
class BufferPool {
public:
    BufferPool(DiskManager& disk, std::size_t pool_size);

    BufferPool(const BufferPool&) = delete;
    BufferPool& operator=(const BufferPool&) = delete;

    // Throws std::runtime_error if all frames are pinned or I/O fails.
    PageGuard fetch_page(page_id_t page_id);

    // Writes every dirty page to disk (does not fsync).
    void flush_all();

    std::size_t pool_size() const { return frames_.size(); }

    // For tests and debugging.
    bool is_cached(page_id_t page_id) const { return page_table_.count(page_id) > 0; }

private:
    friend class PageGuard;

    struct Frame {
        std::unique_ptr<char[]> data;
        page_id_t page_id = 0;
        int pin_count = 0;
        bool dirty = false;
        bool in_use = false;  // holds a page (vs. never used)
        // Position in lru_ while unpinned; lets us remove in O(1).
        std::list<std::size_t>::iterator lru_pos;
    };

    void unpin(std::size_t frame_index, bool dirty);
    // Picks a frame to load a new page into. Throws if none is available.
    std::size_t take_free_or_victim_frame();

    DiskManager& disk_;
    std::vector<Frame> frames_;
    std::unordered_map<page_id_t, std::size_t> page_table_;  // page -> frame
    std::vector<std::size_t> free_frames_;                     // never used
    std::list<std::size_t> lru_;  // unpinned frames; front = least recently used
};
