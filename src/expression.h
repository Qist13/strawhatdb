#pragma once

#include "ast.h"
#include "schema.h"
#include "tuple.h"
#include "value.h"

// Type-checks an expression against a schema and returns its result type.
// This is the "binder": it catches unknown columns and type errors like
// 'a' + 1 *before* we touch any rows, so they're reported even when the
// table is empty.
//
// Pass schema = nullptr for contexts with no row (INSERT ... VALUES), where
// column references aren't allowed. Throws DbError.
ColumnType check_expression(const Expr& expr, const Schema* schema);

// Evaluates a type-checked expression against one row. Throws DbError on
// runtime errors (division by zero, integer overflow).
Value evaluate(const Expr& expr, const Schema* schema, const Tuple* row);
