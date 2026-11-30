#include <cctype>
#include <exception>
#include <iostream>
#include <sstream>
#include <string>

#include "database.h"
#include "error.h"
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
            execute_statement(parse_statement(line), db);
            std::cout << "Executed.\n";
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
