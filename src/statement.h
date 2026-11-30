#pragma once

#include <string>
#include <variant>
#include <vector>

#include "database.h"
#include "schema.h"

// Temporary command syntax, until the SQL parser (step 8) replaces it:
//
//   create table <name> <column>:<type> ...     types: int, text, bool
//   insert <table> <value> ...
//   select <table>
//   delete <table> <column> <value>
//
// Values are whitespace-separated, so text can't contain spaces yet.
// Names are case-insensitive (stored lowercase).

struct CreateTableStmt {
    std::string table;
    Schema schema;
};

// Values stay as raw text here: we can't know their types until we look up
// the table's schema at execution time.
struct InsertStmt {
    std::string table;
    std::vector<std::string> values;
};

struct SelectStmt {
    std::string table;
};

struct DeleteStmt {
    std::string table;
    std::string column;
    std::string value;
};

using Statement = std::variant<CreateTableStmt, InsertStmt, SelectStmt, DeleteStmt>;

// Phase 1: text -> Statement. Throws DbError on bad syntax.
Statement parse_statement(const std::string& input);

// Phase 2: run it. Prints results. Throws DbError on user errors.
void execute_statement(const Statement& statement, Database& db);
