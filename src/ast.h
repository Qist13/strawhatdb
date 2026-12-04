#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "schema.h"
#include "value.h"

// The abstract syntax tree: what the parser produces. It records what the
// user wrote, not whether it makes sense. Names and types are checked
// later, by the binder (expression.h) and planner (planner.h).

// ---- Expressions ----

struct Expr;
using ExprPtr = std::unique_ptr<Expr>;

enum class UnaryOp { Not, Negate };

enum class BinaryOp {
    Or, And,
    Eq, NotEq, Less, LessEq, Greater, GreaterEq,
    Add, Sub, Mul, Div, Mod,
};

struct LiteralExpr {
    Value value;
};

// `name` or `table.name`
struct ColumnRefExpr {
    std::string table;  // empty if unqualified
    std::string name;
};

struct UnaryExpr {
    UnaryOp op;
    ExprPtr operand;
};

struct BinaryExpr {
    BinaryOp op;
    ExprPtr left;
    ExprPtr right;
};

enum class AggFunc { Count, Sum, Min, Max, Avg };

// COUNT(*), SUM(expr), ...: computed over a group of rows, not one row.
struct AggregateExpr {
    AggFunc func;
    ExprPtr arg;  // null for COUNT(*)
};

// A variant can't contain itself directly, so child expressions are held
// through unique_ptr<Expr>.
struct Expr {
    std::variant<LiteralExpr, ColumnRefExpr, UnaryExpr, BinaryExpr, AggregateExpr> node;
};

// Fully parenthesized, e.g. "(1 + (2 * 3))". Handy for checking precedence.
std::string to_string(const Expr& expr);
std::string to_string(BinaryOp op);
std::string to_string(AggFunc func);  // "COUNT", ...

// ---- Statements ----

// CREATE TABLE users (id INT, name TEXT)
struct CreateTableStmt {
    std::string table;
    Schema schema;
};

// CREATE INDEX users_id ON users (id)
struct CreateIndexStmt {
    std::string index;
    std::string table;
    std::string column;
};

// INSERT INTO users [(id, name)] VALUES (1, 'a'), (2, 'b')
struct InsertStmt {
    std::string table;
    std::vector<std::string> columns;      // empty = all, in table order
    std::vector<std::vector<ExprPtr>> rows;
};

// `users` or `users AS u` or `users u`
struct TableRef {
    std::string name;
    std::string alias;  // the name the query uses; same as `name` if none given
};

// JOIN posts p ON u.id = p.user_id    (or `, posts p` with no ON)
struct JoinClause {
    TableRef table;
    ExprPtr on;  // null = cross join (every pair of rows)
};

// expr [AS alias]
struct SelectItem {
    ExprPtr expr;
    std::string alias;  // empty if none
};

struct OrderItem {
    ExprPtr expr;
    bool descending = false;
};

// SELECT * | item, ...
// FROM t [JOIN t2 ON ...]...
// [WHERE expr] [GROUP BY expr, ...] [HAVING expr]
// [ORDER BY expr [ASC|DESC], ...] [LIMIT n [OFFSET m]]
struct SelectStmt {
    std::vector<SelectItem> items;  // empty = *
    TableRef from;
    std::vector<JoinClause> joins;
    ExprPtr where;                  // null = no WHERE
    std::vector<ExprPtr> group_by;
    ExprPtr having;                 // null = no HAVING
    std::vector<OrderItem> order_by;
    std::optional<uint64_t> limit;
    uint64_t offset = 0;
};

// DELETE FROM users [WHERE expr]
struct DeleteStmt {
    std::string table;
    ExprPtr where;  // null = delete every row
};

// UPDATE users SET age = age + 1, name = 'x' [WHERE expr]
struct Assignment {
    std::string column;
    ExprPtr value;
};
struct UpdateStmt {
    std::string table;
    std::vector<Assignment> assignments;
    ExprPtr where;  // null = every row
};

// EXPLAIN SELECT ...: show the plan instead of running it.
struct ExplainStmt {
    SelectStmt select;
};

using Statement = std::variant<CreateTableStmt, CreateIndexStmt, InsertStmt, SelectStmt,
                               UpdateStmt, DeleteStmt, ExplainStmt>;
