#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "buffer_pool.h"
#include "table_heap.h"

// One index entry: a column value plus the RID of the row it came from.
//
// The RID is part of the key, so even when many rows share a value
// (e.g. age = 25), every entry is unique and has one exact place in the
// tree. That makes duplicates and deletes easy: to remove a row's entry,
// look up exactly (value, rid).
struct IndexKey {
    int64_t value = 0;
    RID rid;

    std::strong_ordering operator<=>(const IndexKey& other) const {
        if (auto c = value <=> other.value; c != 0) return c;
        if (auto c = rid.page_id <=> other.rid.page_id; c != 0) return c;
        return rid.slot <=> other.rid.slot;
    }
    bool operator==(const IndexKey&) const = default;
};

// A B+tree of IndexKeys stored in pages of the buffer pool.
//
//                  [ 40 | 80 ]                 internal node: keys + children
//                 /     |     \     (children)
//        [10 20 30] [40 50 60] [80 90]      leaves: the actual entries,
//            ->         ->        ->           linked left to right
//
// - Every node is one page. A node holds hundreds of keys, so the tree is
//   very shallow: 3 levels already index about 20 million rows, and finding
//   a key reads just 3 pages.
// - Internal nodes only route: everything in child i is >= keys[i-1] and
//   < keys[i]. All entries live in the leaves.
// - The leaves are chained, so a range scan finds its first entry and then
//   just walks right.
// - When a node overflows, it splits in two and pushes a separator key up
//   to its parent, which may split in turn. The tree grows at the root, so
//   every leaf is always at the same depth.
//
// Deletes just remove the entry from its leaf; nodes are never merged.
// The tree stays correct, it just may keep some half-empty pages. (Many
// real databases, Postgres included, also skip eager merging.)
//
// Page layout (all nodes):
//   0  u8   type: 1 = leaf, 2 = internal
//   2  u16  number of keys
//   4  u32  leaf: next leaf to the right (0 = none); internal: unused
// Leaf:      keys[]       at 8, 14 bytes each (i64 value, u32 page, u16 slot)
// Internal:  children[]   at 8, u32 each (one more child than keys)
//            keys[]       after room for INTERNAL_CAPACITY + 1 children
class BPlusTree {
public:
    static constexpr std::size_t HEADER_SIZE = 8;
    static constexpr std::size_t KEY_SIZE = 14;
    static constexpr std::size_t CHILD_SIZE = 4;
    static constexpr std::size_t LEAF_CAPACITY = (PAGE_SIZE - HEADER_SIZE) / KEY_SIZE;  // 292
    static constexpr std::size_t INTERNAL_CAPACITY =
        (PAGE_SIZE - HEADER_SIZE - CHILD_SIZE) / (KEY_SIZE + CHILD_SIZE);  // 226

    // Allocates the root page of a new, empty tree.
    static page_id_t create(BufferPool& pool, PageAllocator& allocator);

    // Opens a tree. max_leaf / max_internal are the most keys a node may
    // hold before it splits; tests pass small values to get deep trees
    // from little data.
    BPlusTree(BufferPool& pool, PageAllocator& allocator, page_id_t root,
              std::size_t max_leaf = LEAF_CAPACITY, std::size_t max_internal = INTERNAL_CAPACITY);

    BPlusTree(const BPlusTree&) = delete;
    BPlusTree& operator=(const BPlusTree&) = delete;

    // Returns false if this exact key is already present.
    bool insert(const IndexKey& key);
    // Returns false if the key wasn't present.
    bool erase(const IndexKey& key);

    // Walks entries in key order, starting from a position found by seek().
    // Holds no pins between calls: it keeps a copy of its current leaf and
    // fetches the next leaf only when that copy is used up.
    class Cursor {
    public:
        std::optional<IndexKey> next();

    private:
        friend class BPlusTree;
        explicit Cursor(BPlusTree& tree) : tree_(&tree) {}

        BPlusTree* tree_;
        std::vector<IndexKey> keys_;  // copy of the current leaf
        std::size_t pos_ = 0;
        page_id_t next_leaf_ = 0;
    };

    // A cursor at the first entry whose value is >= `value`.
    Cursor seek(int64_t value);

    // The root's page never changes (see grow_root), so the catalog can
    // record it once.
    page_id_t root() const { return root_; }

    // Checks every B+tree invariant (sorted keys, separators bound their
    // subtrees, all leaves at one depth, leaf chain in order). Throws
    // std::logic_error on a violation. Returns the number of entries.
    // For tests; it reads the whole tree.
    std::size_t check();
    // Number of levels (1 = the root is a leaf).
    std::size_t height();

private:
    // A node decoded from its page. Modifications work on this copy, then
    // store() writes it back.
    struct Node {
        bool leaf = true;
        page_id_t next = 0;               // leaves only
        std::vector<IndexKey> keys;
        std::vector<page_id_t> children;  // internal only: keys.size() + 1
    };

    // What a child tells its parent after splitting: "I kept the smaller
    // keys; the rest are in `right`, and everything there is >= separator."
    struct Split {
        IndexKey separator;
        page_id_t right;
    };

    Node load(page_id_t page_id);
    void store(page_id_t page_id, const Node& node);

    std::optional<Split> insert_into(page_id_t page_id, const IndexKey& key, bool& inserted);
    Split split_leaf(page_id_t page_id, Node& node);
    Split split_internal(page_id_t page_id, Node& node);
    void grow_root(const Split& split);
    page_id_t find_leaf(const IndexKey& key);

    struct CheckState;
    void check_node(page_id_t page_id, const std::optional<IndexKey>& low,
                    const std::optional<IndexKey>& high, std::size_t depth, CheckState& state);

    BufferPool& pool_;
    PageAllocator& allocator_;
    page_id_t root_;
    std::size_t max_leaf_;
    std::size_t max_internal_;
};
