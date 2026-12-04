#pragma once

#include <string>
#include <vector>

#include "ast.h"
#include "catalog.h"
#include "operators.h"

struct Plan {
    OperatorPtr root;
    std::vector<std::string> column_names;  // for display
};

// Turns a SELECT into a tree of operators, binding every expression along
// the way. Throws DbError on unknown tables/columns or type errors, before
// anything runs.
//
// The plan always has this shape (each layer only if the query needs it):
//
//   Limit
//     Projection          SELECT list
//       Sort              ORDER BY
//         Filter          HAVING
//           Aggregate     GROUP BY, COUNT(), SUM(), ...
//         Filter          WHERE
//           NestedLoopJoin ...  (one per JOIN, left-deep)
//             SeqScan or IndexScan     FROM
//
// Sort sits below Projection so ORDER BY can use columns that aren't in
// the SELECT list.
//
// WHERE filters rows before grouping; HAVING filters groups after, so only
// HAVING can use aggregates: `WHERE age > 20 ... HAVING COUNT(*) > 1`.
Plan plan_select(const SelectStmt& stmt, Catalog& catalog);

// How to read one table: an IndexScan when `where` (may be null) limits an
// indexed column to a range, otherwise a SeqScan.
//
// It looks at the AND-ed parts of `where` of the form
//   column <op> constant   or   constant <op> column      (op: = < <= > >=)
// on this table, and intersects them into one range per column. It prefers
// an index with an exact match (=) over one with a range.
//
// The full WHERE still runs as a Filter above the scan; the index just
// means far fewer rows reach it.
OperatorPtr plan_table_access(TableInfo& table, const std::string& alias, const Expr* where);

// Looks up a table by name. Throws DbError if missing.
TableInfo& lookup_table(Catalog& catalog, const std::string& name);
