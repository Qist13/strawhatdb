#pragma once

#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "schema.h"
#include "value.h"

// The abstract syntax tree: what the parser produces. It records what the
// user wrote, not whether it makes sense. Checking names and types against
// the catalog happens later (see expression.h).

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

struct ColumnRefExpr {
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

// A variant can't contain itself directly, so child expressions are held
// through unique_ptr<Expr>.
struct Expr {
    std::variant<LiteralExpr, ColumnRefExpr, UnaryExpr, BinaryExpr> node;
};

// Fully parenthesized, e.g. "(1 + (2 * 3))". Handy for checking precedence.
std::string to_string(const Expr& expr);
std::string to_string(BinaryOp op);

// ---- Statements ----

// CREATE TABLE users (id INT, name TEXT)
struct CreateTableStmt {
    std::string table;
    Schema schema;
};

// INSERT INTO users [(id, name)] VALUES (1, 'a'), (2, 'b')
struct InsertStmt {
    std::string table;
    std::vector<std::string> columns;      // empty = all, in table order
    std::vector<std::vector<ExprPtr>> rows;
};

// SELECT * | expr, ... FROM users [WHERE expr]
struct SelectStmt {
    std::vector<ExprPtr> items;  // empty = *
    std::string table;
    ExprPtr where;               // null = no WHERE
};

// DELETE FROM users [WHERE expr]
struct DeleteStmt {
    std::string table;
    ExprPtr where;  // null = delete every row
};

using Statement = std::variant<CreateTableStmt, InsertStmt, SelectStmt, DeleteStmt>;
