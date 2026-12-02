#include "slotted_page.h"

#include <array>
#include <stdexcept>
#include <string>

#include "bytes.h"

namespace {
constexpr std::size_t NUM_SLOTS_OFFSET = 0;
constexpr std::size_t FREE_END_OFFSET = 2;
constexpr std::size_t NEXT_PAGE_OFFSET = 4;
}  // namespace

// PAGE_SIZE itself must fit in free_end (u16).
static_assert(PAGE_SIZE <= UINT16_MAX);

void SlottedPage::init() {
    write_u16(data_ + NUM_SLOTS_OFFSET, 0);
    write_u16(data_ + FREE_END_OFFSET, static_cast<uint16_t>(PAGE_SIZE));
    write_u32(data_ + NEXT_PAGE_OFFSET, 0);
}

uint16_t SlottedPage::num_slots() const { return read_u16(data_ + NUM_SLOTS_OFFSET); }

page_id_t SlottedPage::next_page() const { return read_u32(data_ + NEXT_PAGE_OFFSET); }

void SlottedPage::set_next_page(page_id_t page_id) { write_u32(data_ + NEXT_PAGE_OFFSET, page_id); }

uint16_t SlottedPage::free_end() const { return read_u16(data_ + FREE_END_OFFSET); }

std::size_t SlottedPage::total_free_space() const {
    std::size_t live_bytes = 0;
    for (slot_id_t s = 0; s < num_slots(); ++s) {
        if (read_u16(slot_ptr(s)) != 0) {
            live_bytes += read_u16(slot_ptr(s) + 2);
        }
    }
    return PAGE_SIZE - slots_end() - live_bytes;
}

std::optional<slot_id_t> SlottedPage::insert(std::span<const char> record) {
    if (record.empty() || record.size() > MAX_RECORD_SIZE) {
        return std::nullopt;
    }

    // Reuse a deleted slot if there is one; otherwise we need a new slot,
    // which costs SLOT_SIZE bytes of free space too.
    std::optional<slot_id_t> reuse;
    for (slot_id_t s = 0; s < num_slots(); ++s) {
        if (read_u16(slot_ptr(s)) == 0) {
            reuse = s;
            break;
        }
    }
    std::size_t needed = record.size() + (reuse ? 0 : SLOT_SIZE);

    if (contiguous_free_space() < needed) {
        if (total_free_space() < needed) {
            return std::nullopt;  // genuinely full
        }
        compact();  // enough space, just fragmented
    }

    slot_id_t slot = reuse ? *reuse : num_slots();
    if (!reuse) {
        write_u16(data_ + NUM_SLOTS_OFFSET, static_cast<uint16_t>(num_slots() + 1));
    }

    auto new_free_end = static_cast<uint16_t>(free_end() - record.size());
    std::memcpy(data_ + new_free_end, record.data(), record.size());
    write_u16(data_ + FREE_END_OFFSET, new_free_end);

    write_u16(slot_ptr(slot), new_free_end);
    write_u16(slot_ptr(slot) + 2, static_cast<uint16_t>(record.size()));
    return slot;
}

std::optional<std::span<const char>> SlottedPage::get(slot_id_t slot) const {
    if (slot >= num_slots()) {
        return std::nullopt;
    }
    uint16_t offset = read_u16(slot_ptr(slot));
    uint16_t length = read_u16(slot_ptr(slot) + 2);
    if (offset == 0) {
        return std::nullopt;  // deleted
    }
    if (offset < slots_end() || offset + length > PAGE_SIZE) {
        throw std::runtime_error("Corrupt page: slot " + std::to_string(slot) +
                                 " points outside the record area");
    }
    return std::span<const char>(data_ + offset, length);
}

bool SlottedPage::erase(slot_id_t slot) {
    if (slot >= num_slots() || read_u16(slot_ptr(slot)) == 0) {
        return false;
    }
    write_u16(slot_ptr(slot), 0);
    write_u16(slot_ptr(slot) + 2, 0);
    return true;
}

bool SlottedPage::update(slot_id_t slot, std::span<const char> record) {
    if (slot >= num_slots() || read_u16(slot_ptr(slot)) == 0) {
        throw std::logic_error("SlottedPage::update: no record in slot " + std::to_string(slot));
    }
    if (record.empty() || record.size() > MAX_RECORD_SIZE) return false;
    uint16_t offset = read_u16(slot_ptr(slot));
    uint16_t length = read_u16(slot_ptr(slot) + 2);

    // Same size or smaller: overwrite where it is. Any leftover bytes are
    // reclaimed by the next compaction.
    if (record.size() <= length) {
        std::memcpy(data_ + offset, record.data(), record.size());
        write_u16(slot_ptr(slot) + 2, static_cast<uint16_t>(record.size()));
        return true;
    }

    // Bigger: the old bytes will be freed, so they count as available space.
    if (total_free_space() + length < record.size()) return false;
    write_u16(slot_ptr(slot), 0);  // drop the old version...
    write_u16(slot_ptr(slot) + 2, 0);
    if (contiguous_free_space() < record.size()) compact();
    auto new_free_end = static_cast<uint16_t>(free_end() - record.size());
    std::memcpy(data_ + new_free_end, record.data(), record.size());  // ...write the new one
    write_u16(data_ + FREE_END_OFFSET, new_free_end);
    write_u16(slot_ptr(slot), new_free_end);
    write_u16(slot_ptr(slot) + 2, static_cast<uint16_t>(record.size()));
    return true;
}

void SlottedPage::compact() {
    // Copy live records into a scratch page, packed against the end, then
    // copy the record area back. Slots keep their numbers; only offsets change.
    std::array<char, PAGE_SIZE> scratch;
    std::size_t end = PAGE_SIZE;

    for (slot_id_t s = 0; s < num_slots(); ++s) {
        uint16_t offset = read_u16(slot_ptr(s));
        uint16_t length = read_u16(slot_ptr(s) + 2);
        if (offset == 0) continue;

        end -= length;
        std::memcpy(scratch.data() + end, data_ + offset, length);
        write_u16(slot_ptr(s), static_cast<uint16_t>(end));
    }

    std::memcpy(data_ + end, scratch.data() + end, PAGE_SIZE - end);
    write_u16(data_ + FREE_END_OFFSET, static_cast<uint16_t>(end));
}
