#include "pager.h"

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

}  // namespace

Pager::Pager(const std::string& filename) {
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

Pager::~Pager() {
    if (fd_ != -1) {
        ::close(fd_);
    }
}

char* Pager::get_page(std::size_t page_num) {
    if (page_num >= TABLE_MAX_PAGES) {
        throw std::runtime_error("Page number out of bounds: " + std::to_string(page_num));
    }

    auto& page = pages_[page_num];
    if (page) {
        return page.get();  // cache hit
    }

    // Cache miss: allocate a zeroed page, then fill it from disk if the
    // file is long enough to contain (part of) this page.
    page = std::make_unique<char[]>(PAGE_SIZE);

    // Round up: a partially written last page still counts as a page.
    std::size_t pages_on_disk = (file_length_ + PAGE_SIZE - 1) / PAGE_SIZE;
    if (page_num < pages_on_disk) {
        off_t offset = static_cast<off_t>(page_num * PAGE_SIZE);
        if (::pread(fd_, page.get(), PAGE_SIZE, offset) == -1) {
            page.reset();
            throw_errno("Error reading page " + std::to_string(page_num));
        }
    }
    return page.get();
}

void Pager::flush(std::size_t page_num, std::size_t size) {
    const auto& page = pages_.at(page_num);
    if (!page) {
        return;
    }

    off_t offset = static_cast<off_t>(page_num * PAGE_SIZE);
    ssize_t written = ::pwrite(fd_, page.get(), size, offset);
    if (written == -1) {
        throw_errno("Error writing page " + std::to_string(page_num));
    }
    if (static_cast<std::size_t>(written) != size) {
        throw std::runtime_error("Short write on page " + std::to_string(page_num));
    }
}

void Pager::sync() {
    if (::fsync(fd_) == -1) {
        throw_errno("Error syncing file");
    }
}
