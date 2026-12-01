#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "ast.h"
#include "database.h"
#include "tuple.h"

// What a statement produced. The REPL decides how to print it; tests can
// inspect it directly.
struct ExecResult {
    std::vector<std::string> column_names;  // SELECT only
    std::vector<Tuple> rows;                // SELECT only
    std::size_t rows_affected = 0;          // INSERT / DELETE
};

// Runs one parsed statement. Throws DbError on user errors (unknown table,
// type mismatch, ...). Everything is checked before any row is written.
ExecResult execute_statement(const Statement& statement, Database& db);
