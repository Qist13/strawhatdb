#include "disk_manager.h"

#include <cerrno>
#include <cstring>
#include <stdexcept>

#include <fcntl.h>     // open
#include <sys/stat.h>  // fstat
#include <unistd.h>    // pread, pwrite, fsync, close

namespace {

[[noreturn]] void throw_errno(const std::string& what) {
    throw std::runtime_error(what + ": " + std::strerror(errno));
}

off_t page_offset(page_id_t page_id) {
    return static_cast<off_t>(page_id) * static_cast<off_t>(PAGE_SIZE);
}

}  // namespace

DiskManager::DiskManager(const std::string& filename) {
    // O_CREAT: create the file if it doesn't exist. 0644 = rw-r--r--.
    fd_ = ::open(filename.c_str(), O_RDWR | O_CREAT, 0644);
    if (fd_ == -1) {
        throw_errno("Unable to open file '" + filename + "'");
    }

    struct stat st {};
    if (::fstat(fd_, &st) == -1) {
        int saved = errno;
        ::close(fd_);
        errno = saved;
        throw_errno("Unable to stat file '" + filename + "'");
    }
    file_length_ = static_cast<std::size_t>(st.st_size);
}

DiskManager::~DiskManager() {
    if (fd_ != -1) {
        ::close(fd_);
    }
}

void DiskManager::read_page(page_id_t page_id, char* out) {
    // pread may return fewer bytes than asked (or 0 past end of file).
    // Keep reading until the page is full or we hit end of file.
    std::size_t total = 0;
    while (total < PAGE_SIZE) {
        ssize_t n = ::pread(fd_, out + total, PAGE_SIZE - total, page_offset(page_id) + total);
        if (n == -1) {
            if (errno == EINTR) continue;  // interrupted by a signal: retry
            throw_errno("Error reading page " + std::to_string(page_id));
        }
        if (n == 0) break;  // end of file
        total += static_cast<std::size_t>(n);
    }
    // Whatever wasn't on disk reads as zero. This matters because buffer
    // pool frames are reused and still hold the previous page's bytes.
    std::memset(out + total, 0, PAGE_SIZE - total);
}

void DiskManager::write_page(page_id_t page_id, const char* data) {
    std::size_t total = 0;
    while (total < PAGE_SIZE) {
        ssize_t n = ::pwrite(fd_, data + total, PAGE_SIZE - total, page_offset(page_id) + total);
        if (n == -1) {
            if (errno == EINTR) continue;
            throw_errno("Error writing page " + std::to_string(page_id));
        }
        total += static_cast<std::size_t>(n);
    }
}

void DiskManager::sync() {
    if (::fsync(fd_) == -1) {
        throw_errno("Error syncing file");
    }
}
