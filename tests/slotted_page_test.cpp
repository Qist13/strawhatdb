// Unit tests for SlottedPage.
#undef NDEBUG
#include <array>
#include <cassert>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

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

void test_next_page_link() {
    Page p;
    assert(p.view.next_page() == 0);  // init: no next page
    p.view.set_next_page(1234);
    assert(p.view.next_page() == 1234);
    // The link lives in the header, so records don't disturb it.
    assert(p.view.insert(bytes_of("data")));
    assert(p.view.next_page() == 1234);
}

}  // namespace

void test_update_in_place_and_grow() {
    Page p;
    auto a = p.view.insert(bytes_of("aaaaaaaa"));
    auto b = p.view.insert(bytes_of("bbbb"));

    // Shrink: same slot, new contents.
    assert(p.view.update(*a, bytes_of("xy")));
    assert(as_string(*p.view.get(*a)) == "xy");
    // Grow: still the same slot; b is untouched.
    assert(p.view.update(*a, bytes_of("a much longer record than before")));
    assert(as_string(*p.view.get(*a)) == "a much longer record than before");
    assert(as_string(*p.view.get(*b)) == "bbbb");

    // Fill the page, then grow b using space freed elsewhere (needs compaction).
    std::vector<char> filler(100, 'f');
    std::vector<slot_id_t> fillers;
    while (auto s = p.view.insert(filler)) fillers.push_back(*s);
    assert(p.view.erase(fillers[0]) && p.view.erase(fillers[5]));
    std::vector<char> big(150, 'B');
    assert(p.view.update(*b, big));
    assert(as_string(*p.view.get(*b)) == std::string(150, 'B'));
    assert(as_string(*p.view.get(*a)) == "a much longer record than before");
    assert(as_string(*p.view.get(fillers[1])) == std::string(100, 'f'));

    // Too big for what's left: refused, and nothing changed.
    std::vector<char> huge(1000, 'H');
    assert(!p.view.update(*b, huge));
    assert(as_string(*p.view.get(*b)) == std::string(150, 'B'));
}

int main() {
    test_insert_and_get();
    test_rejects_empty_and_oversized();
    test_fills_up_exactly();
    test_erase_and_reuse_slot();
    test_compaction_keeps_slots_stable();
    test_next_page_link();
    test_update_in_place_and_grow();
    std::cout << "All slotted page tests passed\n";
    return 0;
}
