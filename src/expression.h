#pragma once

#include <cstddef>
#include <map>
#include <memory>
#include <string>
#include <variant>
#include <vector>

#include "ast.h"
#include "tuple.h"
#include "value.h"

// ---- Scope: the columns an expression can see ----

// One column of an operator's output. `table` is the name the query uses
// for its table (the alias, if one was given), so `u.id` can be resolved.
struct ScopeColumn {
    std::string table;
    std::string name;
    ColumnType type;
};
using Scope = std::vector<ScopeColumn>;

// Finds a column by (optional) table and name. Throws DbError if it's
// missing, or ambiguous (e.g. `id` when two joined tables both have one).
std::size_t resolve_column(const Scope& scope, const std::string& table, const std::string& name);

// ---- Bound expressions ----
//
// The binder turns an AST expression (names, unchecked) into a bound
// expression: every column is replaced by its position in the input row,
// and every node knows its result type. Binding happens once per query;
// evaluation happens once per row and does no name lookups.

struct BoundExpr;
using BoundExprPtr = std::unique_ptr<BoundExpr>;

struct BoundConstant {
    Value value;
};
struct BoundColumn {
    std::size_t index;  // position in the input row
};
struct BoundUnary {
    UnaryOp op;
    BoundExprPtr operand;
};
struct BoundBinary {
    BinaryOp op;
    BoundExprPtr left;
    BoundExprPtr right;
};

struct BoundExpr {
    ColumnType type;
    std::variant<BoundConstant, BoundColumn, BoundUnary, BoundBinary> node;
};

// Resolves names and checks types. scope = nullptr means no row is
// available (INSERT ... VALUES), so column references are errors.
// Aggregates (COUNT, SUM, ...) are errors too, unless `grouped` is given.
// Throws DbError.
//
// `grouped` is for expressions evaluated after GROUP BY (the SELECT list,
// HAVING, ORDER BY). Then `scope` is the Aggregate operator's output, and
// `grouped` maps the text of each group key and aggregate, e.g.
// "(age / 10)" or "COUNT(*)", to its column in that output. Any
// subexpression found in the map becomes a reference to that column; a
// plain column that isn't a group key is an error, since a group has many
// rows and so many different values for it.
using GroupedColumns = std::map<std::string, std::size_t>;
BoundExprPtr bind_expression(const Expr& expr, const Scope* scope,
                             const GroupedColumns* grouped = nullptr);

// Evaluates against one row (may be nullptr if the expression has no
// columns). Throws DbError on runtime errors (division by zero, overflow).
Value evaluate(const BoundExpr& expr, const Tuple* row);
