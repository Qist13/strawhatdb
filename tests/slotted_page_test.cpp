// Unit tests for SlottedPage and row encoding.
#undef NDEBUG
#include <array>
#include <cassert>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include "row.h"
#include "slotted_page.h"

namespace {

std::span<const char> bytes_of(std::string_view s) { return {s.data(), s.size()}; }

std::string as_string(std::span<const char> s) { return {s.data(), s.size()}; }

struct Page {
    std::array<char, PAGE_SIZE> buf{};
    SlottedPage view{buf.data()};
    Page() { view.init(); }
};

void test_insert_and_get() {
    Page p;
    auto a = p.view.insert(bytes_of("hello"));
    auto b = p.view.insert(bytes_of("world!!"));
    assert(a && b && *a == 0 && *b == 1);
    assert(as_string(*p.view.get(*a)) == "hello");
    assert(as_string(*p.view.get(*b)) == "world!!");
    assert(!p.view.get(2));  // never existed
    assert(p.view.num_slots() == 2);
}

void test_rejects_empty_and_oversized() {
    Page p;
    assert(!p.view.insert({}));
    std::vector<char> too_big(SlottedPage::MAX_RECORD_SIZE + 1, 'x');
    assert(!p.view.insert(too_big));
    std::vector<char> just_fits(SlottedPage::MAX_RECORD_SIZE, 'y');
    assert(p.view.insert(just_fits));
    assert(p.view.total_free_space() == 0);
}

// Fill with 100-byte records: each costs 104 bytes (record + slot).
void test_fills_up_exactly() {
    Page p;
    std::vector<char> rec(100, 'r');
    std::size_t count = 0;
    while (p.view.insert(rec)) ++count;
    std::size_t expected = (PAGE_SIZE - SlottedPage::HEADER_SIZE) / (100 + SlottedPage::SLOT_SIZE);
    assert(count == expected);
}

void test_erase_and_reuse_slot() {
    Page p;
    auto a = p.view.insert(bytes_of("aaaa"));
    auto b = p.view.insert(bytes_of("bbbb"));
    assert(p.view.erase(*a));
    assert(!p.view.erase(*a));  // already gone
    assert(!p.view.get(*a));
    assert(as_string(*p.view.get(*b)) == "bbbb");

    auto c = p.view.insert(bytes_of("cc"));
    assert(c && *c == *a);  // reused the deleted slot
    assert(p.view.num_slots() == 2);
}

// Delete every other record from a full page; a big insert only fits after
// compaction, and every surviving record keeps its slot and contents.
void test_compaction_keeps_slots_stable() {
    Page p;
    std::vector<std::string> recs;
    std::vector<slot_id_t> slots;
    for (int i = 0;; ++i) {
        std::string r = "record-" + std::to_string(i) + std::string(90, 'z');
        auto s = p.view.insert(bytes_of(r));
        if (!s) break;
        recs.push_back(r);
        slots.push_back(*s);
    }
    for (std::size_t i = 0; i < slots.size(); i += 2) {
        assert(p.view.erase(slots[i]));
    }

    // Bigger than any single hole left by a delete.
    std::string big(1000, 'B');
    auto s = p.view.insert(bytes_of(big));
    assert(s);
    assert(as_string(*p.view.get(*s)) == big);

    for (std::size_t i = 1; i < slots.size(); i += 2) {
        assert(as_string(*p.view.get(slots[i])) == recs[i]);
    }
}

void test_row_round_trip() {
    Row r{42, "alice", "alice@example.com"};
    auto bytes = serialize_row(r);
    assert(bytes.size() == 4 + 2 + 5 + 2 + 17);  // only as big as the data
    assert(deserialize_row(bytes) == r);

    Row empty{0, "", ""};
    assert(deserialize_row(serialize_row(empty)) == empty);
}

void test_corrupt_row_rejected() {
    auto bytes = serialize_row(Row{1, "bob", "b@x"});
    bool threw = false;
    try {
        deserialize_row(std::span<const char>(bytes.data(), bytes.size() - 1));
    } catch (const std::runtime_error&) {
        threw = true;
    }
    assert(threw);
}

}  // namespace

int main() {
    test_insert_and_get();
    test_rejects_empty_and_oversized();
    test_fills_up_exactly();
    test_erase_and_reuse_slot();
    test_compaction_keeps_slots_stable();
    test_row_round_trip();
    test_corrupt_row_rejected();
    std::cout << "All slotted page tests passed\n";
    return 0;
}
