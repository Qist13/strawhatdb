#include "operators.h"

#include <algorithm>
#include <stdexcept>

#include "error.h"

// ---- SeqScan ----

SeqScanOp::SeqScanOp(TableInfo& table, const std::string& alias) : table_(table), alias_(alias) {
    for (const Column& column : table.schema.columns) {
        output_.push_back({alias, column.name, column.type});
    }
}

void SeqScanOp::open() { scan_.emplace(*table_.heap); }  // fresh scan from the start

std::optional<Row> SeqScanOp::next() {
    auto entry = scan_->next();
    if (!entry) return std::nullopt;
    return Row{deserialize_tuple(table_.schema, entry->second), entry->first};
}

std::string SeqScanOp::describe() const {
    return "SeqScan " + table_.name + (alias_ != table_.name ? " AS " + alias_ : "");
}

// ---- KeyRange ----

void KeyRange::restrict(BinaryOp op, int64_t value) {
    switch (op) {
        case BinaryOp::Eq:
            lo = std::max(lo, value);
            hi = std::min(hi, value);
            break;
        case BinaryOp::GreaterEq:
            lo = std::max(lo, value);
            break;
        case BinaryOp::LessEq:
            hi = std::min(hi, value);
            break;
        // Strict bounds become inclusive ones: id > 5 is id >= 6. Careful at
        // the ends: nothing is > INT64_MAX.
        case BinaryOp::Greater:
            if (value == INT64_MAX) empty = true;
            else lo = std::max(lo, value + 1);
            break;
        case BinaryOp::Less:
            if (value == INT64_MIN) empty = true;
            else hi = std::min(hi, value - 1);
            break;
        default:
            throw std::logic_error("KeyRange::restrict: not a comparison");
    }
    if (lo > hi) empty = true;
}

std::string KeyRange::describe(const std::string& column) const {
    if (empty) return "no rows";
    if (lo == hi) return column + " = " + std::to_string(lo);
    std::string s;
    if (lo != INT64_MIN) s = column + " >= " + std::to_string(lo);
    if (hi != INT64_MAX) s += (s.empty() ? "" : " AND ") + column + " <= " + std::to_string(hi);
    return s.empty() ? "all" : s;
}

// ---- IndexScan ----

IndexScanOp::IndexScanOp(TableInfo& table, const std::string& alias, IndexInfo& index,
                         KeyRange range)
    : table_(table), alias_(alias), index_(index), range_(range) {
    for (const Column& column : table.schema.columns) {
        output_.push_back({alias, column.name, column.type});
    }
}

void IndexScanOp::open() {
    done_ = range_.empty;
    if (!done_) cursor_.emplace(index_.tree->seek(range_.lo));
}

std::optional<Row> IndexScanOp::next() {
    if (done_) return std::nullopt;
    auto key = cursor_->next();
    // Entries are sorted, so the first one past `hi` ends the scan.
    if (!key || key->value > range_.hi) {
        done_ = true;
        return std::nullopt;
    }
    auto bytes = table_.heap->get(key->rid);
    if (!bytes) {
        throw std::runtime_error("Corrupt index " + index_.name + ": points at a missing row");
    }
    return Row{deserialize_tuple(table_.schema, *bytes), key->rid};
}

std::string IndexScanOp::describe() const {
    const std::string& column = table_.schema.columns[index_.column].name;
    return "IndexScan " + table_.name + (alias_ != table_.name ? " AS " + alias_ : "") +
           " USING " + index_.name + " (" + range_.describe(column) + ")";
}

// ---- Filter ----

FilterOp::FilterOp(OperatorPtr child, BoundExprPtr predicate, std::string text)
    : child_(std::move(child)), predicate_(std::move(predicate)), text_(std::move(text)) {
    output_ = child_->output();
}

std::optional<Row> FilterOp::next() {
    while (auto row = child_->next()) {
        if (std::get<bool>(evaluate(*predicate_, &row->values))) {
            return row;
        }
    }
    return std::nullopt;
}

// ---- Projection ----

ProjectionOp::ProjectionOp(OperatorPtr child, std::vector<BoundExprPtr> exprs, Scope output,
                           std::string text)
    : child_(std::move(child)), exprs_(std::move(exprs)), text_(std::move(text)) {
    output_ = std::move(output);
}

std::optional<Row> ProjectionOp::next() {
    auto row = child_->next();
    if (!row) return std::nullopt;
    Tuple out;
    out.reserve(exprs_.size());
    for (const auto& expr : exprs_) {
        out.push_back(evaluate(*expr, &row->values));
    }
    return Row{std::move(out), std::nullopt};  // computed rows have no RID
}

// ---- NestedLoopJoin ----

NestedLoopJoinOp::NestedLoopJoinOp(OperatorPtr left, OperatorPtr right, BoundExprPtr predicate,
                                   std::string text)
    : left_(std::move(left)),
      right_(std::move(right)),
      predicate_(std::move(predicate)),
      text_(std::move(text)) {
    // Output: left's columns followed by right's.
    output_ = left_->output();
    output_.insert(output_.end(), right_->output().begin(), right_->output().end());
}

void NestedLoopJoinOp::open() {
    left_->open();
    current_left_.reset();
}

std::optional<Row> NestedLoopJoinOp::next() {
    while (true) {
        if (!current_left_) {
            current_left_ = left_->next();
            if (!current_left_) return std::nullopt;  // outer input exhausted
            right_->open();                           // rescan inner for this outer row
        }
        while (auto right = right_->next()) {
            Tuple combined = current_left_->values;
            combined.insert(combined.end(), right->values.begin(), right->values.end());
            if (!predicate_ || std::get<bool>(evaluate(*predicate_, &combined))) {
                return Row{std::move(combined), std::nullopt};
            }
        }
        current_left_.reset();  // inner exhausted: move to the next outer row
    }
}

std::string NestedLoopJoinOp::describe() const {
    return predicate_ ? "NestedLoopJoin ON " + text_ : "NestedLoopJoin (cross)";
}

// ---- Aggregate ----

AggregateOp::AggregateOp(OperatorPtr child, std::vector<BoundExprPtr> group_by,
                         std::vector<AggregateSpec> aggregates, Scope output, std::string text)
    : child_(std::move(child)),
      group_by_(std::move(group_by)),
      aggregates_(std::move(aggregates)),
      text_(std::move(text)) {
    output_ = std::move(output);
}

void AggregateOp::accumulate(const AggregateSpec& spec, Accumulator& acc,
                             const Tuple& row) const {
    ++acc.count;
    if (!spec.arg) return;  // COUNT(*)
    Value v = evaluate(*spec.arg, &row);
    switch (spec.func) {
        case AggFunc::Count:
            break;
        case AggFunc::Sum:
        case AggFunc::Avg:
            if (__builtin_add_overflow(acc.sum, std::get<int64_t>(v), &acc.sum)) {
                throw DbError("Integer overflow in " + to_string(spec.func) + "()");
            }
            break;
        case AggFunc::Min:
            if (!acc.best || v < *acc.best) acc.best = std::move(v);
            break;
        case AggFunc::Max:
            if (!acc.best || v > *acc.best) acc.best = std::move(v);
            break;
    }
}

Value AggregateOp::finish(const AggregateSpec& spec, const Accumulator& acc) const {
    switch (spec.func) {
        case AggFunc::Count:
            return acc.count;
        case AggFunc::Sum:
            return acc.sum;  // 0 for no rows (standard SQL says NULL)
        case AggFunc::Avg:
            if (acc.count == 0) break;
            return acc.sum / acc.count;  // integer division: no floats yet
        case AggFunc::Min:
        case AggFunc::Max:
            if (acc.best) return *acc.best;
            break;
    }
    throw DbError(to_string(spec.func) + "() of zero rows is NULL, which isn't supported yet");
}

void AggregateOp::open() {
    child_->open();

    // group values -> one accumulator per aggregate. A std::map keeps the
    // groups sorted, so output order is predictable (real databases usually
    // use a hash table here, and order is then arbitrary).
    std::map<Tuple, std::vector<Accumulator>> groups;
    if (group_by_.empty()) groups[Tuple{}];  // the single group, even if no rows arrive

    while (auto row = child_->next()) {
        Tuple key;
        for (const auto& expr : group_by_) key.push_back(evaluate(*expr, &row->values));
        auto& accs = groups[std::move(key)];
        accs.resize(aggregates_.size());
        for (std::size_t i = 0; i < aggregates_.size(); ++i) {
            accumulate(aggregates_[i], accs[i], row->values);
        }
    }

    results_.clear();
    for (auto& [key, accs] : groups) {
        accs.resize(aggregates_.size());
        Tuple out = key;
        for (std::size_t i = 0; i < aggregates_.size(); ++i) {
            out.push_back(finish(aggregates_[i], accs[i]));
        }
        results_.push_back(std::move(out));
    }
    pos_ = 0;
}

std::optional<Row> AggregateOp::next() {
    if (pos_ >= results_.size()) return std::nullopt;
    return Row{std::move(results_[pos_++]), std::nullopt};
}

// ---- Sort ----

SortOp::SortOp(OperatorPtr child, std::vector<SortKey> keys, std::string text)
    : child_(std::move(child)), keys_(std::move(keys)), text_(std::move(text)) {
    output_ = child_->output();
}

void SortOp::open() {
    child_->open();

    // Evaluate each row's sort keys once, not on every comparison.
    std::vector<std::pair<Tuple, Row>> keyed;
    while (auto row = child_->next()) {
        Tuple key;
        for (const SortKey& k : keys_) key.push_back(evaluate(*k.expr, &row->values));
        keyed.emplace_back(std::move(key), std::move(*row));
    }

    // stable_sort: rows with equal keys keep their input order.
    std::stable_sort(keyed.begin(), keyed.end(), [this](const auto& a, const auto& b) {
        for (std::size_t i = 0; i < keys_.size(); ++i) {
            if (a.first[i] == b.first[i]) continue;
            bool less = a.first[i] < b.first[i];
            return keys_[i].descending ? !less : less;
        }
        return false;
    });

    rows_.clear();
    for (auto& [key, row] : keyed) rows_.push_back(std::move(row));
    pos_ = 0;
}

std::optional<Row> SortOp::next() {
    if (pos_ >= rows_.size()) return std::nullopt;
    return std::move(rows_[pos_++]);
}

// ---- Limit ----

LimitOp::LimitOp(OperatorPtr child, std::optional<uint64_t> limit, uint64_t offset)
    : child_(std::move(child)), limit_(limit), offset_(offset) {
    output_ = child_->output();
}

void LimitOp::open() {
    child_->open();
    skipped_ = 0;
    emitted_ = 0;
}

std::optional<Row> LimitOp::next() {
    // Checked first, so once the limit is reached the child isn't asked
    // for more rows: the scan below simply stops.
    if (limit_ && emitted_ >= *limit_) return std::nullopt;
    while (skipped_ < offset_) {
        if (!child_->next()) return std::nullopt;
        ++skipped_;
    }
    auto row = child_->next();
    if (row) ++emitted_;
    return row;
}

std::string LimitOp::describe() const {
    std::string s = "Limit";
    if (limit_) s += " " + std::to_string(*limit_);
    if (offset_) s += " OFFSET " + std::to_string(offset_);
    return s;
}

// ---- EXPLAIN ----

namespace {
void explain_into(const Operator& op, int depth, std::vector<std::string>& out) {
    out.push_back(std::string(depth * 2, ' ') + op.describe());
    for (const Operator* child : op.children()) explain_into(*child, depth + 1, out);
}
}  // namespace

std::vector<std::string> explain(const Operator& root) {
    std::vector<std::string> lines;
    explain_into(root, 0, lines);
    return lines;
}
