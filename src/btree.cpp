#include "btree.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <string>

#include "bytes.h"

namespace {

constexpr uint8_t LEAF_TYPE = 1;
constexpr uint8_t INTERNAL_TYPE = 2;

constexpr std::size_t TYPE_OFFSET = 0;
constexpr std::size_t COUNT_OFFSET = 2;
constexpr std::size_t NEXT_OFFSET = 4;
constexpr std::size_t INTERNAL_KEYS_OFFSET =
    BPlusTree::HEADER_SIZE + (BPlusTree::INTERNAL_CAPACITY + 1) * BPlusTree::CHILD_SIZE;

static_assert(BPlusTree::HEADER_SIZE + BPlusTree::LEAF_CAPACITY * BPlusTree::KEY_SIZE <=
              PAGE_SIZE);
static_assert(INTERNAL_KEYS_OFFSET + BPlusTree::INTERNAL_CAPACITY * BPlusTree::KEY_SIZE <=
              PAGE_SIZE);

IndexKey read_key(const char* p) {
    IndexKey key;
    std::memcpy(&key.value, p, sizeof(key.value));
    key.rid.page_id = read_u32(p + 8);
    key.rid.slot = read_u16(p + 12);
    return key;
}

void write_key(char* p, const IndexKey& key) {
    std::memcpy(p, &key.value, sizeof(key.value));
    write_u32(p + 8, key.rid.page_id);
    write_u16(p + 12, key.rid.slot);
}

[[noreturn]] void corrupt(page_id_t page_id, const std::string& why) {
    throw std::runtime_error("Corrupt index page " + std::to_string(page_id) + ": " + why);
}

// Which child of an internal node can contain `key`: the number of
// separators <= key. (Separator i is the smallest key in child i + 1.)
std::size_t child_index(const std::vector<IndexKey>& keys, const IndexKey& key) {
    return static_cast<std::size_t>(std::upper_bound(keys.begin(), keys.end(), key) -
                                    keys.begin());
}

}  // namespace

// ---- Page encoding ----

BPlusTree::Node BPlusTree::load(page_id_t page_id) {
    if (page_id == 0 || page_id >= allocator_.num_pages()) {
        corrupt(page_id, "page number out of range");
    }
    PageGuard page = pool_.fetch_page(page_id);
    const char* data = page.data();

    Node node;
    uint8_t type = static_cast<uint8_t>(data[TYPE_OFFSET]);
    std::size_t count = read_u16(data + COUNT_OFFSET);
    if (type == LEAF_TYPE) {
        if (count > LEAF_CAPACITY) corrupt(page_id, "too many keys");
        node.leaf = true;
        node.next = read_u32(data + NEXT_OFFSET);
        for (std::size_t i = 0; i < count; ++i) {
            node.keys.push_back(read_key(data + HEADER_SIZE + i * KEY_SIZE));
        }
    } else if (type == INTERNAL_TYPE) {
        if (count == 0 || count > INTERNAL_CAPACITY) corrupt(page_id, "bad key count");
        node.leaf = false;
        for (std::size_t i = 0; i <= count; ++i) {
            node.children.push_back(read_u32(data + HEADER_SIZE + i * CHILD_SIZE));
        }
        for (std::size_t i = 0; i < count; ++i) {
            node.keys.push_back(read_key(data + INTERNAL_KEYS_OFFSET + i * KEY_SIZE));
        }
    } else {
        corrupt(page_id, "not an index page");
    }
    return node;
}

void BPlusTree::store(page_id_t page_id, const Node& node) {
    PageGuard page = pool_.fetch_page(page_id);
    char* data = page.data();
    std::memset(data, 0, PAGE_SIZE);
    data[TYPE_OFFSET] = static_cast<char>(node.leaf ? LEAF_TYPE : INTERNAL_TYPE);
    write_u16(data + COUNT_OFFSET, static_cast<uint16_t>(node.keys.size()));
    if (node.leaf) {
        write_u32(data + NEXT_OFFSET, node.next);
        for (std::size_t i = 0; i < node.keys.size(); ++i) {
            write_key(data + HEADER_SIZE + i * KEY_SIZE, node.keys[i]);
        }
    } else {
        for (std::size_t i = 0; i < node.children.size(); ++i) {
            write_u32(data + HEADER_SIZE + i * CHILD_SIZE, node.children[i]);
        }
        for (std::size_t i = 0; i < node.keys.size(); ++i) {
            write_key(data + INTERNAL_KEYS_OFFSET + i * KEY_SIZE, node.keys[i]);
        }
    }
    page.mark_dirty();
}

// ---- Setup ----

page_id_t BPlusTree::create(BufferPool& pool, PageAllocator& allocator) {
    page_id_t page_id = allocator.allocate();
    PageGuard page = pool.fetch_page(page_id);
    std::memset(page.data(), 0, PAGE_SIZE);
    page.data()[TYPE_OFFSET] = static_cast<char>(LEAF_TYPE);  // empty leaf
    page.mark_dirty();
    return page_id;
}

BPlusTree::BPlusTree(BufferPool& pool, PageAllocator& allocator, page_id_t root,
                     std::size_t max_leaf, std::size_t max_internal)
    : pool_(pool),
      allocator_(allocator),
      root_(root),
      max_leaf_(max_leaf),
      max_internal_(max_internal) {
    // A split must leave at least one key on each side.
    if (max_leaf < 2 || max_leaf > LEAF_CAPACITY || max_internal < 3 ||
        max_internal > INTERNAL_CAPACITY) {
        throw std::invalid_argument("Bad B+tree node size");
    }
}

// ---- Insert ----

bool BPlusTree::insert(const IndexKey& key) {
    bool inserted = false;
    if (auto split = insert_into(root_, key, inserted)) {
        grow_root(*split);
    }
    return inserted;
}

// Inserts into the subtree at page_id. If that node had to split, returns
// the new right half so the caller can link it in.
std::optional<BPlusTree::Split> BPlusTree::insert_into(page_id_t page_id, const IndexKey& key,
                                                       bool& inserted) {
    Node node = load(page_id);

    if (node.leaf) {
        auto it = std::lower_bound(node.keys.begin(), node.keys.end(), key);
        if (it != node.keys.end() && *it == key) return std::nullopt;  // already there
        node.keys.insert(it, key);
        inserted = true;
        if (node.keys.size() <= max_leaf_) {
            store(page_id, node);
            return std::nullopt;
        }
        return split_leaf(page_id, node);
    }

    // Internal: descend into the one child whose range covers the key.
    std::size_t i = child_index(node.keys, key);
    auto child_split = insert_into(node.children[i], key, inserted);
    if (!child_split) return std::nullopt;

    // The child split: its new right sibling goes just after it.
    node.keys.insert(node.keys.begin() + static_cast<std::ptrdiff_t>(i), child_split->separator);
    node.children.insert(node.children.begin() + static_cast<std::ptrdiff_t>(i) + 1,
                         child_split->right);
    if (node.keys.size() <= max_internal_) {
        store(page_id, node);
        return std::nullopt;
    }
    return split_internal(page_id, node);
}

// [10 20 30 40 50]  ->  [10 20] -> [30 40 50]     separator 30 is *copied* up
//
// The separator stays in the right leaf, because leaves hold the real
// entries.
BPlusTree::Split BPlusTree::split_leaf(page_id_t page_id, Node& node) {
    std::size_t mid = node.keys.size() / 2;
    Node right;
    right.leaf = true;
    right.keys.assign(node.keys.begin() + static_cast<std::ptrdiff_t>(mid), node.keys.end());
    node.keys.resize(mid);

    // Splice the new leaf into the chain: node -> right -> node's old next.
    page_id_t right_id = allocator_.allocate();
    right.next = node.next;
    node.next = right_id;

    store(right_id, right);
    store(page_id, node);
    return Split{right.keys.front(), right_id};
}

// keys     [10 20 30 40]           ->  [10 20]        [40]     30 *moves* up
// children  a  b  c  d  e              a  b  c        d  e
//
// The middle key leaves the node entirely: internal keys only route, and
// the parent will route with it.
BPlusTree::Split BPlusTree::split_internal(page_id_t page_id, Node& node) {
    std::size_t mid = node.keys.size() / 2;
    IndexKey separator = node.keys[mid];

    Node right;
    right.leaf = false;
    right.keys.assign(node.keys.begin() + static_cast<std::ptrdiff_t>(mid) + 1, node.keys.end());
    right.children.assign(node.children.begin() + static_cast<std::ptrdiff_t>(mid) + 1,
                          node.children.end());
    node.keys.resize(mid);
    node.children.resize(mid + 1);

    page_id_t right_id = allocator_.allocate();
    store(right_id, right);
    store(page_id, node);
    return Split{separator, right_id};
}

// The root split. Normally you'd make a new root page above the two halves,
// but then the root's page number would change and the catalog would have
// to be updated. Instead the root page stays put: its contents (the left
// half) move to a fresh page, and the root page becomes an internal node
// over the two halves. This is the only way the tree gets taller.
void BPlusTree::grow_root(const Split& split) {
    Node left = load(root_);
    page_id_t left_id = allocator_.allocate();
    store(left_id, left);

    Node root;
    root.leaf = false;
    root.keys = {split.separator};
    root.children = {left_id, split.right};
    store(root_, root);
}

// ---- Lookup and delete ----

page_id_t BPlusTree::find_leaf(const IndexKey& key) {
    page_id_t page_id = root_;
    // A path can't be longer than the number of pages (guards a corrupt cycle).
    for (uint32_t steps = 0; steps <= allocator_.num_pages(); ++steps) {
        Node node = load(page_id);
        if (node.leaf) return page_id;
        page_id = node.children[child_index(node.keys, key)];
    }
    corrupt(root_, "cycle in tree");
}

bool BPlusTree::erase(const IndexKey& key) {
    page_id_t page_id = find_leaf(key);
    Node node = load(page_id);
    auto it = std::lower_bound(node.keys.begin(), node.keys.end(), key);
    if (it == node.keys.end() || *it != key) return false;
    node.keys.erase(it);
    store(page_id, node);
    return true;
}

BPlusTree::Cursor BPlusTree::seek(int64_t value) {
    // The smallest possible key with this value: RID (0, 0) sorts first.
    IndexKey start{value, RID{0, 0}};
    page_id_t leaf_id = find_leaf(start);
    Node leaf = load(leaf_id);

    Cursor cursor(*this);
    cursor.pos_ = static_cast<std::size_t>(
        std::lower_bound(leaf.keys.begin(), leaf.keys.end(), start) - leaf.keys.begin());
    cursor.keys_ = std::move(leaf.keys);
    cursor.next_leaf_ = leaf.next;
    return cursor;
}

std::optional<IndexKey> BPlusTree::Cursor::next() {
    // Leaves can be empty (after deletes), so keep walking until one isn't.
    while (pos_ >= keys_.size()) {
        if (next_leaf_ == 0) return std::nullopt;
        Node leaf = tree_->load(next_leaf_);
        if (!leaf.leaf) corrupt(next_leaf_, "leaf chain points at an internal node");
        keys_ = std::move(leaf.keys);
        next_leaf_ = leaf.next;
        pos_ = 0;
    }
    return keys_[pos_++];
}

// ---- Invariant checking ----

struct BPlusTree::CheckState {
    std::vector<page_id_t> leaves;  // in key order, as found by the descent
    std::optional<std::size_t> leaf_depth;
    std::size_t entries = 0;
};

void BPlusTree::check_node(page_id_t page_id, const std::optional<IndexKey>& low,
                           const std::optional<IndexKey>& high, std::size_t depth,
                           CheckState& state) {
    auto fail = [&](const std::string& why) {
        throw std::logic_error("B+tree page " + std::to_string(page_id) + ": " + why);
    };

    Node node = load(page_id);
    for (std::size_t i = 0; i < node.keys.size(); ++i) {
        if (i > 0 && !(node.keys[i - 1] < node.keys[i])) fail("keys out of order");
        if (low && node.keys[i] < *low) fail("key below its subtree's range");
        if (high && !(node.keys[i] < *high)) fail("key above its subtree's range");
    }

    if (node.leaf) {
        if (state.leaf_depth && *state.leaf_depth != depth) fail("leaves at different depths");
        state.leaf_depth = depth;
        state.leaves.push_back(page_id);
        state.entries += node.keys.size();
        if (node.keys.size() > max_leaf_) fail("leaf over capacity");
        return;
    }

    if (node.keys.empty() || node.keys.size() > max_internal_) fail("bad internal key count");
    for (std::size_t i = 0; i < node.children.size(); ++i) {
        std::optional<IndexKey> child_low = i == 0 ? low : node.keys[i - 1];
        std::optional<IndexKey> child_high = i == node.keys.size() ? high : node.keys[i];
        check_node(node.children[i], child_low, child_high, depth + 1, state);
    }
}

std::size_t BPlusTree::check() {
    CheckState state;
    check_node(root_, std::nullopt, std::nullopt, 0, state);

    // Following the leaf chain must visit exactly the leaves the descent
    // found, in the same order.
    page_id_t page_id = state.leaves.front();
    for (std::size_t i = 0; i < state.leaves.size(); ++i) {
        if (page_id != state.leaves[i]) {
            throw std::logic_error("B+tree leaf chain is out of order");
        }
        page_id = load(page_id).next;
    }
    if (page_id != 0) throw std::logic_error("B+tree leaf chain doesn't end at the last leaf");
    return state.entries;
}

std::size_t BPlusTree::height() {
    std::size_t levels = 1;
    Node node = load(root_);
    while (!node.leaf) {
        node = load(node.children.front());
        ++levels;
    }
    return levels;
}
