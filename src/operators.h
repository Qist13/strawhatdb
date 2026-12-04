#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "catalog.h"
#include "expression.h"
#include "table_heap.h"
#include "tuple.h"

// The executor, in the iterator ("Volcano") model.
//
// Every operator has the same interface:
//   open()  start (or restart) producing rows
//   next()  return the next row, or nullopt when done
//
// Operators form a tree. Each one pulls rows from its children by calling
// their next(), does its job, and hands rows up to its parent. The root's
// next() is called by whoever wants results. For example:
//
//   SELECT name FROM users WHERE id > 1 LIMIT 2
//
//   Limit 2              <- asks Projection for rows until it has 2
//     Projection name    <- asks Filter for a row, keeps only `name`
//       Filter id > 1    <- asks SeqScan for rows until one matches
//         SeqScan users  <- reads rows from the table heap
//
// Rows flow up one at a time, so most operators use almost no memory, and
// LIMIT stops the scan early. Sort is the exception: it must see every row
// before it can return the first one (a "pipeline breaker").

struct Row {
    Tuple values;
    // Where the row is stored. Only set for rows that come straight from a
    // table (through SeqScan and Filter); DELETE uses it.
    std::optional<RID> rid;
};

class Operator {
public:
    virtual ~Operator() = default;

    virtual void open() = 0;
    virtual std::optional<Row> next() = 0;

    // The columns of the rows this operator produces.
    const Scope& output() const { return output_; }

    // One line for EXPLAIN, e.g. "Filter (id > 1)".
    virtual std::string describe() const = 0;
    virtual std::vector<const Operator*> children() const { return {}; }

protected:
    Scope output_;
};

using OperatorPtr = std::unique_ptr<Operator>;

// Reads every live row of a table.
class SeqScanOp : public Operator {
public:
    SeqScanOp(TableInfo& table, const std::string& alias);
    void open() override;
    std::optional<Row> next() override;
    std::string describe() const override;

private:
    TableInfo& table_;
    std::string alias_;
    std::optional<TableScan> scan_;
};

// An inclusive range of INT values, lo <= value <= hi, built up from
// conditions like `id > 3 AND id <= 10`.
struct KeyRange {
    int64_t lo = INT64_MIN;
    int64_t hi = INT64_MAX;
    bool empty = false;  // e.g. `id > 5 AND id < 3`: no value can match

    // Narrows the range by `column <op> value`. op must be =, <, <=, > or >=.
    void restrict(BinaryOp op, int64_t value);
    // e.g. "id = 5", "id >= 3 AND id <= 10", "id <= 9"
    std::string describe(const std::string& column) const;
};

// Reads only the rows whose indexed column falls in a range: seeks the
// B+tree to the start of the range, walks the leaves until the end of the
// range, and fetches each row from the heap by its RID.
//
// Rows come out in index order, not table order.
class IndexScanOp : public Operator {
public:
    IndexScanOp(TableInfo& table, const std::string& alias, IndexInfo& index, KeyRange range);
    void open() override;
    std::optional<Row> next() override;
    std::string describe() const override;

private:
    TableInfo& table_;
    std::string alias_;
    IndexInfo& index_;
    KeyRange range_;
    std::optional<BPlusTree::Cursor> cursor_;
    bool done_ = true;
};

// Passes on only the rows where the predicate is true.
class FilterOp : public Operator {
public:
    FilterOp(OperatorPtr child, BoundExprPtr predicate, std::string text);
    void open() override { child_->open(); }
    std::optional<Row> next() override;
    std::string describe() const override { return "Filter " + text_; }
    std::vector<const Operator*> children() const override { return {child_.get()}; }

private:
    OperatorPtr child_;
    BoundExprPtr predicate_;
    std::string text_;
};

// Computes the output columns (the SELECT list) for each row.
class ProjectionOp : public Operator {
public:
    ProjectionOp(OperatorPtr child, std::vector<BoundExprPtr> exprs, Scope output,
                 std::string text);
    void open() override { child_->open(); }
    std::optional<Row> next() override;
    std::string describe() const override { return "Projection " + text_; }
    std::vector<const Operator*> children() const override { return {child_.get()}; }

private:
    OperatorPtr child_;
    std::vector<BoundExprPtr> exprs_;
    std::string text_;
};

// For each row of the left (outer) input, rescans the whole right (inner)
// input and emits every combined row where the condition holds. O(n * m),
// simple, and works for any condition. (A hash join is faster for `=`.)
class NestedLoopJoinOp : public Operator {
public:
    // predicate may be null: cross join.
    NestedLoopJoinOp(OperatorPtr left, OperatorPtr right, BoundExprPtr predicate,
                     std::string text);
    void open() override;
    std::optional<Row> next() override;
    std::string describe() const override;
    std::vector<const Operator*> children() const override { return {left_.get(), right_.get()}; }

private:
    OperatorPtr left_;
    OperatorPtr right_;
    BoundExprPtr predicate_;
    std::string text_;
    std::optional<Row> current_left_;
};

// One aggregate the Aggregate operator computes, e.g. SUM(age).
struct AggregateSpec {
    AggFunc func;
    BoundExprPtr arg;  // null for COUNT(*)
};

// Groups its input rows by the GROUP BY values and computes the aggregates
// for each group. Outputs one row per group: the group values, then the
// aggregate results.
//
// With no GROUP BY, all rows form one group, so there is always exactly one
// output row, even for an empty input (COUNT(*) = 0).
//
// Like Sort, it must read all of its input before returning anything.
class AggregateOp : public Operator {
public:
    AggregateOp(OperatorPtr child, std::vector<BoundExprPtr> group_by,
                std::vector<AggregateSpec> aggregates, Scope output, std::string text);
    void open() override;
    std::optional<Row> next() override;
    std::string describe() const override { return "Aggregate " + text_; }
    std::vector<const Operator*> children() const override { return {child_.get()}; }

private:
    // Running totals for one aggregate in one group.
    struct Accumulator {
        int64_t count = 0;
        int64_t sum = 0;
        std::optional<Value> best;  // MIN / MAX so far
    };
    void accumulate(const AggregateSpec& spec, Accumulator& acc, const Tuple& row) const;
    Value finish(const AggregateSpec& spec, const Accumulator& acc) const;

    OperatorPtr child_;
    std::vector<BoundExprPtr> group_by_;
    std::vector<AggregateSpec> aggregates_;
    std::string text_;
    std::vector<Tuple> results_;
    std::size_t pos_ = 0;
};

struct SortKey {
    BoundExprPtr expr;
    bool descending = false;
};

// Reads all of its input, sorts it, then returns rows in order.
class SortOp : public Operator {
public:
    SortOp(OperatorPtr child, std::vector<SortKey> keys, std::string text);
    void open() override;
    std::optional<Row> next() override;
    std::string describe() const override { return "Sort " + text_; }
    std::vector<const Operator*> children() const override { return {child_.get()}; }

private:
    OperatorPtr child_;
    std::vector<SortKey> keys_;
    std::string text_;
    std::vector<Row> rows_;
    std::size_t pos_ = 0;
};

// Skips `offset` rows, then returns at most `limit` rows.
class LimitOp : public Operator {
public:
    LimitOp(OperatorPtr child, std::optional<uint64_t> limit, uint64_t offset);
    void open() override;
    std::optional<Row> next() override;
    std::string describe() const override;
    std::vector<const Operator*> children() const override { return {child_.get()}; }

private:
    OperatorPtr child_;
    std::optional<uint64_t> limit_;
    uint64_t offset_;
    uint64_t skipped_ = 0;
    uint64_t emitted_ = 0;
};

// The plan as an indented tree, one operator per line.
std::vector<std::string> explain(const Operator& root);
