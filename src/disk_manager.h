#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

constexpr std::size_t PAGE_SIZE = 4096;

using page_id_t = uint32_t;

// Reads and writes whole pages of the database file. Page i lives at byte
// offset i * PAGE_SIZE. Knows nothing about caching or what's in a page.
//
// Errors are reported as std::runtime_error.
class DiskManager {
public:
    explicit DiskManager(const std::string& filename);
    ~DiskManager();

    // Owns a file descriptor, so copying would double-close it.
    DiskManager(const DiskManager&) = delete;
    DiskManager& operator=(const DiskManager&) = delete;

    // Size of the file when it was opened.
    std::size_t file_length() const { return file_length_; }

    // Fills `out` (PAGE_SIZE bytes) with the page. Bytes past the end of the
    // file read as zero, so new pages start out blank.
    void read_page(page_id_t page_id, char* out);

    // Writes PAGE_SIZE bytes from `data` to the page's slot in the file.
    void write_page(page_id_t page_id, const char* data);

    // Asks the OS to push written data to the physical disk.
    void sync();

private:
    int fd_ = -1;
    std::size_t file_length_ = 0;
};
