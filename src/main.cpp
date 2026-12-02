#include <cctype>
#include <exception>
#include <iostream>
#include <sstream>
#include <string>

#include <algorithm>
#include <vector>

#include "database.h"
#include "error.h"
#include "lexer.h"
#include "parser.h"
#include "statement.h"

enum class MetaCommandResult {
    Exit,
    Handled,
    Unrecognized,
};

void print_schema(const TableInfo& table) {
    std::cout << table.name << " (";
    for (std::size_t i = 0; i < table.schema.columns.size(); ++i) {
        const Column& column = table.schema.columns[i];
        if (i) std::cout << ", ";
        std::cout << column.name << ' ' << type_name(column.type);
    }
    std::cout << ")\n";
    for (const IndexInfo* index : table.indexes) {
        std::cout << "  index " << index->name << " ON ("
                  << table.schema.columns[index->column].name << ")\n";
    }
}

// Meta-commands start with '.' and control the REPL itself, not the database.
MetaCommandResult handle_meta_command(const std::string& line, Database& db) {
    std::istringstream stream(line);
    std::string command, arg, extra;
    stream >> command >> arg >> extra;
    // Table names are stored lowercase.
    for (char& c : arg) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    if (command == ".exit" && arg.empty()) {
        return MetaCommandResult::Exit;
    }
    if (command == ".tables" && arg.empty()) {
        for (const TableInfo* table : db.catalog().user_tables()) {
            std::cout << table->name << '\n';
        }
        return MetaCommandResult::Handled;
    }
    if (command == ".schema" && extra.empty()) {
        if (arg.empty()) {
            for (const TableInfo* table : db.catalog().user_tables()) {
                print_schema(*table);
            }
        } else if (const TableInfo* table = db.catalog().find_table(arg)) {
            print_schema(*table);
        } else {
            std::cout << "Error: No such table: " << arg << '\n';
        }
        return MetaCommandResult::Handled;
    }
    return MetaCommandResult::Unrecognized;
}

std::string plural(std::size_t n, const char* word) {
    return std::to_string(n) + " " + word + (n == 1 ? "" : "s");
}

// Prints rows as an aligned table:
//   id | name
//   ---+------
//   1  | alice
void print_table(const ExecResult& result) {
    const auto& names = result.column_names;
    std::vector<std::vector<std::string>> cells;
    std::vector<std::size_t> width(names.size());
    for (std::size_t c = 0; c < names.size(); ++c) width[c] = names[c].size();
    for (const Tuple& row : result.rows) {
        auto& line = cells.emplace_back();
        for (std::size_t c = 0; c < row.size(); ++c) {
            line.push_back(value_to_string(row[c]));
            width[c] = std::max(width[c], line.back().size());
        }
    }

    auto print_line = [&](const std::vector<std::string>& line) {
        for (std::size_t c = 0; c < line.size(); ++c) {
            if (c) std::cout << " | ";
            std::cout << line[c];
            if (c + 1 < line.size()) std::cout << std::string(width[c] - line[c].size(), ' ');
        }
        std::cout << '\n';
    };

    print_line(names);
    for (std::size_t c = 0; c < width.size(); ++c) {
        if (c) std::cout << "-+-";
        std::cout << std::string(width[c], '-');
    }
    std::cout << '\n';
    for (const auto& line : cells) print_line(line);
    std::cout << '(' << plural(result.rows.size(), "row") << ")\n";
}

void print_result(const Statement& statement, const ExecResult& result) {
    if (std::holds_alternative<SelectStmt>(statement)) {
        print_table(result);
    } else if (std::holds_alternative<ExplainStmt>(statement)) {
        for (const Tuple& line : result.rows) std::cout << value_to_string(line[0]) << '\n';
    } else if (std::holds_alternative<CreateTableStmt>(statement)) {
        std::cout << "Table created.\n";
    } else if (std::holds_alternative<CreateIndexStmt>(statement)) {
        std::cout << "Index created.\n";
    } else if (std::holds_alternative<InsertStmt>(statement)) {
        std::cout << "Inserted " << plural(result.rows_affected, "row") << ".\n";
    } else if (std::holds_alternative<UpdateStmt>(statement)) {
        std::cout << "Updated " << plural(result.rows_affected, "row") << ".\n";
    } else {
        std::cout << "Deleted " << plural(result.rows_affected, "row") << ".\n";
    }
}

// Runs until .exit or end of input.
void run_repl(Database& db) {
    std::string line;

    while (true) {
        std::cout << "strawhat> " << std::flush;

        // Read: getline fails on EOF (Ctrl-D), so exit cleanly.
        if (!std::getline(std::cin, line)) {
            std::cout << '\n';
            break;
        }

        if (line.find_first_not_of(" \t") == std::string::npos) {
            continue;
        }

        // Eval + Print
        if (line[0] == '.') {
            switch (handle_meta_command(line, db)) {
                case MetaCommandResult::Exit:
                    return;
                case MetaCommandResult::Handled:
                    break;
                case MetaCommandResult::Unrecognized:
                    std::cout << "Unrecognized command: " << line << '\n';
                    break;
            }
            continue;
        }

        // User errors are reported and the REPL continues. Anything else
        // (I/O failure, corruption) propagates to main and ends the program.
        try {
            // Parse the whole line first: a syntax error anywhere means
            // none of its statements run.
            for (const Statement& statement : parse_sql(line)) {
                print_result(statement, execute_statement(statement, db));
            }
        } catch (const ParseError& e) {
            // Point at the problem:   select * form users
            //                                  ^
            std::cout << "  " << line << '\n'
                      << "  " << std::string(e.position(), ' ') << "^\n"
                      << "Error: " << e.what() << '\n';
        } catch (const DbError& e) {
            std::cout << "Error: " << e.what() << '\n';
        }
    }
}

int main(int argc, char* argv[]) {
    if (argc < 2) {
        std::cerr << "Usage: " << argv[0] << " <database file>\n";
        return 1;
    }

    try {
        Database db(argv[1]);
        run_repl(db);
        db.close();  // flush pages to disk
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << '\n';
        return 1;
    }
    return 0;
}
