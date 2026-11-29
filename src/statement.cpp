#include "statement.h"

#include <charconv>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <sstream>

namespace {

// Syntax: insert <id> <username> <email>
PrepareResult prepare_insert(std::istringstream& args, Statement& statement) {
    std::string id_str, username, email, extra;
    if (!(args >> id_str >> username >> email) || (args >> extra)) {
        return PrepareResult::SyntaxError;
    }

    // Parse into a wider signed type so we can detect negatives/overflow.
    int64_t id = 0;
    const char* first = id_str.data();
    const char* last = first + id_str.size();
    auto [ptr, ec] = std::from_chars(first, last, id);
    if (ec == std::errc::result_out_of_range) {
        return PrepareResult::IdOutOfRange;
    }
    if (ec != std::errc() || ptr != last) {
        return PrepareResult::SyntaxError;
    }
    if (id < 0) {
        return PrepareResult::NegativeId;
    }
    if (id > std::numeric_limits<uint32_t>::max()) {
        return PrepareResult::IdOutOfRange;
    }

    if (username.size() > COLUMN_USERNAME_SIZE || email.size() > COLUMN_EMAIL_SIZE) {
        return PrepareResult::StringTooLong;
    }

    statement.type = StatementType::Insert;
    statement.row_to_insert = Row{};  // zero all bytes, including padding after '\0'
    statement.row_to_insert.id = static_cast<uint32_t>(id);
    std::memcpy(statement.row_to_insert.username, username.c_str(), username.size() + 1);
    std::memcpy(statement.row_to_insert.email, email.c_str(), email.size() + 1);
    return PrepareResult::Success;
}

void print_row(const Row& row) {
    std::cout << '(' << row.id << ", " << row.username << ", " << row.email << ")\n";
}

}  // namespace

PrepareResult prepare_statement(const std::string& input, Statement& statement) {
    std::istringstream stream(input);
    std::string keyword;
    stream >> keyword;

    if (keyword == "insert") {
        return prepare_insert(stream, statement);
    }
    if (keyword == "select") {
        std::string extra;
        if (stream >> extra) {
            return PrepareResult::SyntaxError;
        }
        statement.type = StatementType::Select;
        return PrepareResult::Success;
    }
    return PrepareResult::Unrecognized;
}

ExecuteResult execute_statement(const Statement& statement, Table& table) {
    switch (statement.type) {
        case StatementType::Insert:
            if (table.is_full()) {
                return ExecuteResult::TableFull;
            }
            table.insert_row(statement.row_to_insert);
            return ExecuteResult::Success;

        case StatementType::Select:
            for (std::size_t i = 0; i < table.num_rows(); ++i) {
                print_row(table.read_row(i));
            }
            return ExecuteResult::Success;
    }
    return ExecuteResult::Success;  // unreachable; silences -Wreturn-type
}
