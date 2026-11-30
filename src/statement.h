#pragma once

#include <cstdint>
#include <string>

#include "row.h"
#include "table.h"

enum class StatementType {
    Insert,
    Select,
    Delete,
};

struct Statement {
    StatementType type = StatementType::Select;
    Row row_to_insert;     // Insert
    uint32_t id_to_delete = 0;  // Delete
};

enum class PrepareResult {
    Success,
    SyntaxError,
    StringTooLong,
    NegativeId,
    IdOutOfRange,
    Unrecognized,
};

enum class ExecuteResult {
    Success,
};

// Phase 1: turn text into a Statement (later: the SQL parser).
PrepareResult prepare_statement(const std::string& input, Statement& statement);

// Phase 2: run the Statement against the table (later: the executor).
ExecuteResult execute_statement(const Statement& statement, Table& table);
