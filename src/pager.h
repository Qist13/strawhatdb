#pragma once

#include <array>
#include <cstddef>
#include <memory>
#include <string>

constexpr std::size_t PAGE_SIZE = 4096;
constexpr std::size_t TABLE_MAX_PAGES = 100;

// The pager owns the database file and an in-memory cache of its pages.
// Callers ask for a page by number; the pager loads it from disk on a cache
// miss and writes it back when asked to flush.
//
// Errors (I/O failures, too many pages) are reported as std::runtime_error.
class Pager {
public:
    explicit Pager(const std::string& filename);
    ~Pager();

    // Owns a file descriptor, so copying would double-close it.
    Pager(const Pager&) = delete;
    Pager& operator=(const Pager&) = delete;

    std::size_t file_length() const { return file_length_; }

    // Returns the page, reading it from disk if it isn't cached yet.
    char* get_page(std::size_t page_num);

    // Writes the first `size` bytes of a cached page back to disk.
    // Does nothing if the page was never loaded (so it can't have changed).
    void flush(std::size_t page_num, std::size_t size);

    // Asks the OS to push written data to the physical disk.
    void sync();

private:
    int fd_ = -1;
    std::size_t file_length_ = 0;
    std::array<std::unique_ptr<char[]>, TABLE_MAX_PAGES> pages_;
};
