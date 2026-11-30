#include <exception>
#include <iostream>
#include <string>

#include "statement.h"
#include "table.h"

enum class MetaCommandResult {
    Exit,
    Unrecognized,
};

// Meta-commands start with '.' and control the REPL itself, not the database.
MetaCommandResult handle_meta_command(const std::string& line) {
    if (line == ".exit") {
        return MetaCommandResult::Exit;
    }
    return MetaCommandResult::Unrecognized;
}

// Runs until .exit or end of input.
void run_repl(Table& table) {
    std::string line;

    while (true) {
        std::cout << "strawhat> " << std::flush;

        // Read: getline fails on EOF (Ctrl-D), so exit cleanly.
        if (!std::getline(std::cin, line)) {
            std::cout << '\n';
            break;
        }

        if (line.empty()) {
            continue;
        }

        // Eval + Print
        if (line[0] == '.') {
            switch (handle_meta_command(line)) {
                case MetaCommandResult::Exit:
                    return;
                case MetaCommandResult::Unrecognized:
                    std::cout << "Unrecognized command: " << line << '\n';
                    break;
            }
            continue;
        }

        Statement statement;
        switch (prepare_statement(line, statement)) {
            case PrepareResult::Success:
                break;
            case PrepareResult::SyntaxError:
                std::cout << "Syntax error. Could not parse statement.\n";
                continue;
            case PrepareResult::StringTooLong:
                std::cout << "String is too long.\n";
                continue;
            case PrepareResult::NegativeId:
                std::cout << "ID must be non-negative.\n";
                continue;
            case PrepareResult::IdOutOfRange:
                std::cout << "ID is out of range.\n";
                continue;
            case PrepareResult::Unrecognized:
                std::cout << "Unrecognized statement: " << line << '\n';
                continue;
        }

        switch (execute_statement(statement, table)) {
            case ExecuteResult::Success:
                std::cout << "Executed.\n";
                break;
            case ExecuteResult::TableFull:
                std::cout << "Error: Table full.\n";
                break;
        }
    }
}

int main(int argc, char* argv[]) {
    if (argc < 2) {
        std::cerr << "Usage: " << argv[0] << " <database file>\n";
        return 1;
    }

    try {
        Table table(argv[1]);
        run_repl(table);
        table.close();  // flush pages to disk
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << '\n';
        return 1;
    }
    return 0;
}
