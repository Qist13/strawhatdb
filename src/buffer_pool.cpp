#include "buffer_pool.h"

#include <cassert>
#include <stdexcept>
#include <utility>

// ---- PageGuard ----

PageGuard::~PageGuard() { release(); }

PageGuard::PageGuard(PageGuard&& other) noexcept
    : pool_(std::exchange(other.pool_, nullptr)),
      frame_(other.frame_),
      data_(std::exchange(other.data_, nullptr)),
      dirty_(other.dirty_) {}

PageGuard& PageGuard::operator=(PageGuard&& other) noexcept {
    if (this != &other) {
        release();  // drop our current pin first
        pool_ = std::exchange(other.pool_, nullptr);
        frame_ = other.frame_;
        data_ = std::exchange(other.data_, nullptr);
        dirty_ = other.dirty_;
    }
    return *this;
}

void PageGuard::release() {
    if (pool_) {
        pool_->unpin(frame_, dirty_);
        pool_ = nullptr;
        data_ = nullptr;
    }
}

// ---- BufferPool ----

BufferPool::BufferPool(DiskManager& disk, std::size_t pool_size)
    : disk_(disk), frames_(pool_size) {
    if (pool_size == 0) {
        throw std::invalid_argument("Buffer pool size must be at least 1");
    }
    for (std::size_t i = 0; i < pool_size; ++i) {
        frames_[i].data = std::make_unique<char[]>(PAGE_SIZE);
        // Pop from the back, so push in reverse to hand out frame 0 first.
        free_frames_.push_back(pool_size - 1 - i);
    }
}

PageGuard BufferPool::fetch_page(page_id_t page_id) {
    // Hit: page is already in a frame.
    if (auto it = page_table_.find(page_id); it != page_table_.end()) {
        Frame& frame = frames_[it->second];
        if (frame.pin_count == 0) {
            lru_.erase(frame.lru_pos);  // pinned pages aren't eviction candidates
        }
        ++frame.pin_count;
        return PageGuard(this, it->second, frame.data.get());
    }

    // Miss: find a frame, then load the page into it.
    std::size_t index = take_free_or_victim_frame();
    Frame& frame = frames_[index];
    try {
        disk_.read_page(page_id, frame.data.get());
    } catch (...) {
        free_frames_.push_back(index);  // don't lose the frame
        throw;
    }

    frame.page_id = page_id;
    frame.pin_count = 1;
    frame.dirty = false;
    frame.in_use = true;
    page_table_[page_id] = index;
    return PageGuard(this, index, frame.data.get());
}

std::size_t BufferPool::take_free_or_victim_frame() {
    // Prefer a frame that has never held a page.
    if (!free_frames_.empty()) {
        std::size_t index = free_frames_.back();
        free_frames_.pop_back();
        return index;
    }

    if (lru_.empty()) {
        throw std::runtime_error("Buffer pool exhausted: all " + std::to_string(frames_.size()) +
                                 " frames are pinned");
    }

    // Evict the least recently used unpinned page.
    std::size_t index = lru_.front();
    Frame& victim = frames_[index];
    assert(victim.pin_count == 0 && victim.in_use);

    if (victim.dirty) {
        // Write before touching any bookkeeping: if this throws, the pool
        // is still consistent and the victim is still cached.
        disk_.write_page(victim.page_id, victim.data.get());
        victim.dirty = false;
    }

    lru_.pop_front();
    page_table_.erase(victim.page_id);
    victim.in_use = false;
    return index;
}

void BufferPool::unpin(std::size_t frame_index, bool dirty) {
    Frame& frame = frames_[frame_index];
    assert(frame.pin_count > 0);
    frame.dirty = frame.dirty || dirty;
    if (--frame.pin_count == 0) {
        // Most recently used goes to the back.
        frame.lru_pos = lru_.insert(lru_.end(), frame_index);
    }
}

void BufferPool::flush_all() {
    for (Frame& frame : frames_) {
        if (frame.in_use && frame.dirty) {
            disk_.write_page(frame.page_id, frame.data.get());
            frame.dirty = false;
        }
    }
}
