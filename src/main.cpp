#include <iostream>
#include <string>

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

int main() {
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
                    return 0;
                case MetaCommandResult::Unrecognized:
                    std::cout << "Unrecognized command: " << line << '\n';
                    break;
            }
            continue;
        }

        std::cout << "Unrecognized statement: " << line << '\n';
    }

    return 0;
}
