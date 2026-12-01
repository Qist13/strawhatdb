// Tests for the B+tree: splits, duplicates, deletes, range scans, and
// persistence. Every test compares against std::set as the source of truth.
#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <iostream>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "btree.h"
#include "buffer_pool.h"
#include "disk_manager.h"
#include "table_heap.h"

namespace {

std::string temp_db_path(const char* name) {
    std::string path = std::string("/tmp/strawhatdb_test_") + name + ".db";
    std::remove(path.c_str());
    return path;
}

// A file with a pool and allocator, but no catalog: just pages.
struct Storage {
    DiskManager disk;
    BufferPool pool;
    PageAllocator allocator{1};  // page 0 unused, like the real header

    explicit Storage(const std::string& path, std::size_t frames = 16)
        : disk(path), pool(disk, frames) {}
};

IndexKey K(int64_t value, page_id_t page = 1, slot_id_t slot = 0) {
    return IndexKey{value, RID{page, slot}};
}

// Every entry from the start, via the leaf chain.
std::vector<IndexKey> all_entries(BPlusTree& tree) {
    std::vector<IndexKey> out;
    auto cursor = tree.seek(INT64_MIN);
    while (auto key = cursor.next()) out.push_back(*key);
    return out;
}

void expect_same(BPlusTree& tree, const std::set<IndexKey>& expected) {
    assert(tree.check() == expected.size());
    assert(all_entries(tree) == std::vector<IndexKey>(expected.begin(), expected.end()));
}

void test_empty_tree() {
    Storage s(temp_db_path("bt_empty"));
    BPlusTree tree(s.pool, s.allocator, BPlusTree::create(s.pool, s.allocator));
    assert(tree.height() == 1);
    assert(tree.check() == 0);
    assert(!tree.seek(0).next());
    assert(!tree.erase(K(5)));
}

void test_splits_keep_order() {
    Storage s(temp_db_path("bt_splits"));
    page_id_t root = BPlusTree::create(s.pool, s.allocator);
    // Tiny nodes: 3 keys per node, so 200 keys make a tall tree.
    BPlusTree tree(s.pool, s.allocator, root, 3, 3);

    std::set<IndexKey> expected;
    for (int64_t v = 0; v < 200; ++v) {  // ascending: the classic worst case
        assert(tree.insert(K(v)));
        expected.insert(K(v));
        assert(tree.check() == expected.size());
    }
    expect_same(tree, expected);
    assert(tree.height() >= 5);
    assert(tree.root() == root);  // root page never moves

    assert(!tree.insert(K(50)));  // exact duplicate rejected
}

void test_duplicate_values() {
    Storage s(temp_db_path("bt_dups"));
    BPlusTree tree(s.pool, s.allocator, BPlusTree::create(s.pool, s.allocator), 4, 4);

    // 100 rows all with value 7, plus neighbors. Same value, different RIDs.
    std::set<IndexKey> expected;
    for (slot_id_t i = 0; i < 100; ++i) {
        expected.insert(K(7, 2, i));
        assert(tree.insert(K(7, 2, i)));
    }
    tree.insert(K(6));
    tree.insert(K(8));
    expected.insert(K(6));
    expected.insert(K(8));
    expect_same(tree, expected);

    // seek(7) must land on the *first* 7, even though 7s span many leaves.
    auto cursor = tree.seek(7);
    for (slot_id_t i = 0; i < 100; ++i) assert(*cursor.next() == K(7, 2, i));
    assert(cursor.next()->value == 8);
}

void test_random_against_set() {
    Storage s(temp_db_path("bt_random"), 8);  // small pool: catches pin leaks
    BPlusTree tree(s.pool, s.allocator, BPlusTree::create(s.pool, s.allocator), 5, 4);

    std::mt19937 rng(42);
    std::uniform_int_distribution<int64_t> value(-500, 500);
    std::uniform_int_distribution<int> slot(0, 3);
    std::set<IndexKey> expected;

    for (int round = 0; round < 4000; ++round) {
        IndexKey key = K(value(rng), 1, static_cast<slot_id_t>(slot(rng)));
        if (rng() % 3 == 0) {
            assert(tree.erase(key) == (expected.erase(key) == 1));
        } else {
            assert(tree.insert(key) == expected.insert(key).second);
        }
        if (round % 500 == 0) expect_same(tree, expected);
    }
    expect_same(tree, expected);

    // Range scans: seek(v) then read while value <= hi.
    for (int64_t lo = -510; lo <= 510; lo += 37) {
        int64_t hi = lo + 40;
        std::vector<IndexKey> got;
        auto cursor = tree.seek(lo);
        while (auto key = cursor.next()) {
            if (key->value > hi) break;
            got.push_back(*key);
        }
        std::vector<IndexKey> want(expected.lower_bound(K(lo, 0, 0)),
                                   expected.lower_bound(K(hi + 1, 0, 0)));
        assert(got == want);
    }

    // Delete everything: the tree is empty again, but still valid.
    for (const IndexKey& key : expected) assert(tree.erase(key));
    assert(tree.check() == 0);
    assert(!tree.seek(INT64_MIN).next());
}

void test_full_size_nodes() {
    Storage s(temp_db_path("bt_full"));
    BPlusTree tree(s.pool, s.allocator, BPlusTree::create(s.pool, s.allocator));
    // 50,000 keys with real node sizes is still only 3 levels.
    for (int64_t v = 0; v < 50000; ++v) {
        tree.insert(K((v * 7919) % 50000, 1, 0));  // scrambled order
    }
    assert(tree.check() == 50000);
    assert(tree.height() == 3);
    auto cursor = tree.seek(12345);
    assert(cursor.next()->value == 12345 && cursor.next()->value == 12346);
}

void test_persistence() {
    std::string path = temp_db_path("bt_persist");
    page_id_t root;
    uint32_t num_pages;
    std::set<IndexKey> expected;
    {
        Storage s(path);
        root = BPlusTree::create(s.pool, s.allocator);
        BPlusTree tree(s.pool, s.allocator, root, 4, 4);
        for (int64_t v = 0; v < 300; ++v) {
            tree.insert(K(v * 3 % 301));
            expected.insert(K(v * 3 % 301));
        }
        num_pages = s.allocator.num_pages();
        s.pool.flush_all();
    }
    {
        Storage s(path);
        PageAllocator allocator(num_pages);
        BPlusTree tree(s.pool, allocator, root, 4, 4);
        expect_same(tree, expected);
    }
}

}  // namespace

int main() {
    test_empty_tree();
    test_splits_keep_order();
    test_duplicate_values();
    test_random_against_set();
    test_full_size_nodes();
    test_persistence();
    std::cout << "All B+tree tests passed\n";
    return 0;
}
