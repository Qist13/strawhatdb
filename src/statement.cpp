#include "statement.h"

#include <algorithm>
#include <cctype>
#include <iostream>
#include <sstream>

#include "error.h"
#include "tuple.h"

namespace {

std::string lowercase(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::vector<std::string> split_words(const std::string& input) {
    std::istringstream stream(input);
    std::vector<std::string> words;
    for (std::string w; stream >> w;) words.push_back(w);
    return words;
}

[[noreturn]] void syntax_error(const std::string& usage) {
    throw DbError("Syntax error. Usage: " + usage);
}

Statement parse_create(const std::vector<std::string>& w) {
    const char* usage = "create table <name> <column>:<type> ...";
    if (w.size() < 4 || lowercase(w[1]) != "table") syntax_error(usage);

    CreateTableStmt stmt;
    stmt.table = lowercase(w[2]);
    for (std::size_t i = 3; i < w.size(); ++i) {
        auto colon = w[i].find(':');
        if (colon == std::string::npos) syntax_error(usage);
        std::string type_str = lowercase(w[i].substr(colon + 1));
        auto type = parse_type(type_str);
        if (!type) {
            throw DbError("Unknown type '" + type_str + "' (use int, text or bool)");
        }
        stmt.schema.columns.push_back({lowercase(w[i].substr(0, colon)), *type});
    }
    return stmt;
}

Statement parse_insert(const std::vector<std::string>& w) {
    if (w.size() < 3) syntax_error("insert <table> <value> ...");
    return InsertStmt{lowercase(w[1]), {w.begin() + 2, w.end()}};
}

Statement parse_select(const std::vector<std::string>& w) {
    if (w.size() != 2) syntax_error("select <table>");
    return SelectStmt{lowercase(w[1])};
}

Statement parse_delete(const std::vector<std::string>& w) {
    if (w.size() != 4) syntax_error("delete <table> <column> <value>");
    return DeleteStmt{lowercase(w[1]), lowercase(w[2]), w[3]};
}

TableInfo& lookup(Database& db, const std::string& name) {
    TableInfo* table = db.catalog().find_table(name);
    if (!table) {
        throw DbError("No such table: " + name);
    }
    return *table;
}

void require_writable(const TableInfo& table) {
    if (table.is_system) {
        throw DbError("Table " + table.name + " is read-only");
    }
}

void print_tuple(const Tuple& tuple) {
    std::cout << '(';
    for (std::size_t i = 0; i < tuple.size(); ++i) {
        if (i) std::cout << ", ";
        std::cout << value_to_string(tuple[i]);
    }
    std::cout << ")\n";
}

// One overload per statement kind; std::visit picks the right one.
struct Executor {
    Database& db;

    void operator()(const CreateTableStmt& stmt) {
        db.catalog().create_table(stmt.table, stmt.schema);
    }

    void operator()(const InsertStmt& stmt) {
        TableInfo& table = lookup(db, stmt.table);
        require_writable(table);
        const auto& columns = table.schema.columns;
        if (stmt.values.size() != columns.size()) {
            throw DbError("Table " + table.name + " has " + std::to_string(columns.size()) +
                          " columns, got " + std::to_string(stmt.values.size()) + " values");
        }

        // "Binding": now that we know the schema, give each value its type.
        Tuple tuple;
        for (std::size_t i = 0; i < columns.size(); ++i) {
            tuple.push_back(parse_value(stmt.values[i], columns[i].type));
        }
        table.heap->insert(serialize_tuple(table.schema, tuple));
    }

    void operator()(const SelectStmt& stmt) {
        TableInfo& table = lookup(db, stmt.table);
        TableScan scan(*table.heap);
        while (auto entry = scan.next()) {
            print_tuple(deserialize_tuple(table.schema, entry->second));
        }
    }

    void operator()(const DeleteStmt& stmt) {
        TableInfo& table = lookup(db, stmt.table);
        require_writable(table);
        auto index = table.schema.find(stmt.column);
        if (!index) {
            throw DbError("No column " + stmt.column + " in table " + table.name);
        }
        Value target = parse_value(stmt.value, table.schema.columns[*index].type);

        std::size_t deleted = 0;
        TableScan scan(*table.heap);
        while (auto entry = scan.next()) {
            Tuple tuple = deserialize_tuple(table.schema, entry->second);
            if (tuple[*index] == target) {
                table.heap->erase(entry->first);
                ++deleted;
            }
        }
        std::cout << "Deleted " << deleted << (deleted == 1 ? " row.\n" : " rows.\n");
    }
};

}  // namespace

Statement parse_statement(const std::string& input) {
    auto words = split_words(input);
    if (words.empty()) syntax_error("create | insert | select | delete ...");

    std::string keyword = lowercase(words[0]);
    if (keyword == "create") return parse_create(words);
    if (keyword == "insert") return parse_insert(words);
    if (keyword == "select") return parse_select(words);
    if (keyword == "delete") return parse_delete(words);
    throw DbError("Unrecognized statement: " + words[0]);
}

void execute_statement(const Statement& statement, Database& db) {
    std::visit(Executor{db}, statement);
}
