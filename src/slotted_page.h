#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "disk_manager.h"

using slot_id_t = uint16_t;

// A non-owning view that interprets a PAGE_SIZE buffer as a slotted page,
// which stores variable-length records:
//
//   +--------+--------+--------+-----+------------------+------+------+
//   | header | slot 0 | slot 1 | ... |   free space     | rec1 | rec0 |
//   +--------+--------+--------+-----+------------------+------+------+
//   0        4                       ^ slots end        ^ free_end    PAGE_SIZE
//
//   header: num_slots (u16), free_end (u16)
//   slot:   offset (u16), length (u16); offset 0 means "deleted"
//
// The slot array grows forward, record data grows backward from the end,
// and free space is the gap between them. A record's slot number never
// changes, even when compaction moves its bytes, so (page, slot) is a
// stable address for a record.
class SlottedPage {
public:
    static constexpr std::size_t HEADER_SIZE = 4;
    static constexpr std::size_t SLOT_SIZE = 4;
    // Largest record that fits in an otherwise empty page.
    static constexpr std::size_t MAX_RECORD_SIZE = PAGE_SIZE - HEADER_SIZE - SLOT_SIZE;

    explicit SlottedPage(char* data) : data_(data) {}

    // Formats the buffer as an empty slotted page. Must be called on a new
    // page before anything else (a zeroed page is NOT a valid empty page).
    void init();

    // Stores a copy of the record. Returns its slot, or nullopt if the
    // page doesn't have room. May compact the page to make room.
    std::optional<slot_id_t> insert(std::span<const char> record);

    // Returns the record's bytes (pointing into the page), or nullopt if
    // the slot doesn't exist or was deleted. Throws on corrupt slot data.
    std::optional<std::span<const char>> get(slot_id_t slot) const;

    // Marks the slot deleted. Its bytes are reclaimed lazily, by the next
    // compaction. Returns false if there was no live record there.
    bool erase(slot_id_t slot);

    uint16_t num_slots() const;

    // Bytes available for new records (and their slots) if we compacted.
    std::size_t total_free_space() const;

private:
    uint16_t free_end() const;
    std::size_t slots_end() const { return HEADER_SIZE + num_slots() * SLOT_SIZE; }
    std::size_t contiguous_free_space() const { return free_end() - slots_end(); }

    // Slides all live records to the end of the page so the free space is
    // one contiguous gap. Slot numbers stay the same.
    void compact();

    char* slot_ptr(slot_id_t slot) const { return data_ + HEADER_SIZE + slot * SLOT_SIZE; }

    char* data_;
};
