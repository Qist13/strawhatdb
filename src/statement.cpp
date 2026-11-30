#include "statement.h"

#include <charconv>
#include <iostream>
#include <limits>
#include <sstream>
#include <vector>

namespace {

// Parses a non-negative 32-bit id.
PrepareResult parse_id(const std::string& text, uint32_t& out) {
    // Parse into a wider signed type so we can detect negatives/overflow.
    int64_t id = 0;
    const char* first = text.data();
    const char* last = first + text.size();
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
    out = static_cast<uint32_t>(id);
    return PrepareResult::Success;
}

// Syntax: insert <id> <username> <email>
PrepareResult prepare_insert(std::istringstream& args, Statement& statement) {
    std::string id_str, username, email, extra;
    if (!(args >> id_str >> username >> email) || (args >> extra)) {
        return PrepareResult::SyntaxError;
    }

    uint32_t id = 0;
    if (auto result = parse_id(id_str, id); result != PrepareResult::Success) {
        return result;
    }

    if (username.size() > COLUMN_USERNAME_SIZE || email.size() > COLUMN_EMAIL_SIZE) {
        return PrepareResult::StringTooLong;
    }

    statement.type = StatementType::Insert;
    statement.row_to_insert = Row{id, std::move(username), std::move(email)};
    return PrepareResult::Success;
}

// Syntax: delete <id>   (deletes every row with that id)
PrepareResult prepare_delete(std::istringstream& args, Statement& statement) {
    std::string id_str, extra;
    if (!(args >> id_str) || (args >> extra)) {
        return PrepareResult::SyntaxError;
    }
    if (auto result = parse_id(id_str, statement.id_to_delete); result != PrepareResult::Success) {
        return result;
    }
    statement.type = StatementType::Delete;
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
    if (keyword == "delete") {
        return prepare_delete(stream, statement);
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
            table.insert_row(statement.row_to_insert);
            return ExecuteResult::Success;

        case StatementType::Select: {
            TableScan scan(table);
            while (auto entry = scan.next()) {
                print_row(entry->second);
            }
            return ExecuteResult::Success;
        }

        case StatementType::Delete: {
            std::size_t deleted = 0;
            TableScan scan(table);
            while (auto entry = scan.next()) {
                if (entry->second.id == statement.id_to_delete) {
                    table.delete_row(entry->first);
                    ++deleted;
                }
            }
            std::cout << "Deleted " << deleted << (deleted == 1 ? " row.\n" : " rows.\n");
            return ExecuteResult::Success;
        }
    }
    return ExecuteResult::Success;  // unreachable; silences -Wreturn-type
}
