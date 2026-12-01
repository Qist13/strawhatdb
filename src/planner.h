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
//         Filter          WHERE
//           NestedLoopJoin ...  (one per JOIN, left-deep)
//             SeqScan     FROM
//
// Sort sits below Projection so ORDER BY can use columns that aren't in
// the SELECT list.
Plan plan_select(const SelectStmt& stmt, Catalog& catalog);

// Looks up a table by name. Throws DbError if missing.
TableInfo& lookup_table(Catalog& catalog, const std::string& name);
