// Tests for the lexer, parser, type checker, evaluator, and SQL end to end.
#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <functional>
#include <iostream>
#include <limits>
#include <string>

#include "database.h"
#include "expression.h"
#include "parser.h"
#include "statement.h"

namespace {

std::string temp_db_path(const char* name) {
    std::string path = std::string("/tmp/strawhatdb_test_") + name + ".db";
    std::remove(path.c_str());
    return path;
}

template <typename E = DbError>
bool throws(const std::function<void()>& f) {
    try {
        f();
    } catch (const E&) {
        return true;
    }
    return false;
}

// Position of the ParseError thrown by f, or -1 if none.
long error_position(const std::function<void()>& f) {
    try {
        f();
    } catch (const ParseError& e) {
        return static_cast<long>(e.position());
    }
    return -1;
}

std::string parsed(const std::string& expr) { return to_string(*parse_expression(expr)); }

Value eval(const std::string& expr) {
    ExprPtr e = parse_expression(expr);
    return evaluate(*bind_expression(*e, nullptr), nullptr);
}

// ---- Lexer ----

void test_lexer_basics() {
    auto t = tokenize("SeLeCt Name, 42 FROM users WHERE x <= 'it''s' -- comment");
    assert(t[0].type == TokenType::Keyword && t[0].text == "SELECT");
    assert(t[1].type == TokenType::Identifier && t[1].text == "name");  // lowercased
    assert(t[2].type == TokenType::Symbol && t[2].text == ",");
    assert(t[3].type == TokenType::Integer && t[3].text == "42");
    assert(t[7].type == TokenType::Identifier && t[7].text == "x");
    assert(t[8].type == TokenType::Symbol && t[8].text == "<=");        // one token, not two
    assert(t[9].type == TokenType::String && t[9].text == "it's");      // '' unescaped
    assert(t[10].type == TokenType::End);                               // comment skipped
    assert(t.size() == 11);
    assert(t[1].position == 7);

    assert(tokenize("a <> b")[1].text == "!=");  // <> is normalized to !=
}

void test_lexer_errors() {
    assert(error_position([] { tokenize("select 'oops"); }) == 7);
    assert(error_position([] { tokenize("select @"); }) == 7);
    assert(error_position([] { tokenize("select 12abc"); }) == 7);
}

// ---- Parser ----

void test_precedence() {
    assert(parsed("1 + 2 * 3") == "(1 + (2 * 3))");
    assert(parsed("(1 + 2) * 3") == "((1 + 2) * 3)");
    assert(parsed("1 - 2 - 3") == "((1 - 2) - 3)");  // left-associative
    assert(parsed("a = 1 OR b = 2 AND c = 3") == "((a = 1) OR ((b = 2) AND (c = 3)))");
    assert(parsed("NOT a = 1 AND b") == "((NOT (a = 1)) AND b)");
    assert(parsed("-x * 2") == "((-x) * 2)");
    assert(parsed("- -5") == "(--5)");
    assert(parsed("a + 1 < b * 2") == "((a + 1) < (b * 2))");
}

void test_statements() {
    auto stmts = parse_sql("CREATE TABLE t (id INT, name text, ok BOOL); select * from t;");
    assert(stmts.size() == 2);
    auto& create = std::get<CreateTableStmt>(stmts[0]);
    assert(create.table == "t");
    assert((create.schema.columns ==
            std::vector<Column>{{"id", ColumnType::Int}, {"name", ColumnType::Text},
                                {"ok", ColumnType::Bool}}));
    auto& sel = std::get<SelectStmt>(stmts[1]);
    assert(sel.items.empty() && sel.from.name == "t" && sel.from.alias == "t" && !sel.where);

    auto ins = parse_sql("insert into t (name, id) values ('a', 1), ('b', 2)");
    auto& insert = std::get<InsertStmt>(ins[0]);
    assert((insert.columns == std::vector<std::string>{"name", "id"}));
    assert(insert.rows.size() == 2 && insert.rows[1].size() == 2);

    auto del = parse_sql("DELETE FROM t WHERE id > 5");
    assert(to_string(*std::get<DeleteStmt>(del[0]).where) == "(id > 5)");

    assert(parse_sql("").empty());
    assert(parse_sql(";;").empty());
}

void test_syntax_errors() {
    //                                       0123456789012345
    assert(error_position([] { parse_sql("select * form t"); }) == 9);
    assert(error_position([] { parse_sql("select from t"); }) == 7);
    assert(error_position([] { parse_sql("create table t ()"); }) == 16);
    assert(error_position([] { parse_sql("create table t (a FLOAT)"); }) == 18);
    assert(error_position([] { parse_sql("select * from t where"); }) == 21);
    assert(error_position([] { parse_sql("select * from t select"); }) == 16);  // missing ;
    assert(error_position([] { parse_sql("select * from select"); }) == 14);    // keyword as name
    assert(error_position([] { parse_sql("select 1 < 2 < 3 from t"); }) == 13); // no chaining
    assert(error_position([] { parse_sql("select 9223372036854775808 from t"); }) == 7);
}

// ---- Type checking and evaluation ----

void test_evaluation() {
    assert(eval("1 + 2 * 3") == Value{int64_t{7}});
    assert(eval("7 / 2") == Value{int64_t{3}});
    assert(eval("-7 % 3") == Value{int64_t{-1}});
    assert(eval("'abc' < 'abd'") == Value{true});
    assert(eval("NOT (1 = 1) OR 2 > 1") == Value{true});
    assert(eval("-9223372036854775808") == Value{std::numeric_limits<int64_t>::min()});
    // Short-circuit: the division by zero is never evaluated.
    assert(eval("1 = 2 AND 1 / 0 = 1") == Value{false});
    assert(eval("1 = 1 OR 1 / 0 = 1") == Value{true});
}

void test_type_and_runtime_errors() {
    assert(throws([] { eval("'a' + 1"); }));
    assert(throws([] { eval("1 = 'a'"); }));
    assert(throws([] { eval("1 AND true"); }));
    assert(throws([] { eval("NOT 5"); }));
    assert(throws([] { eval("-'x'"); }));
    assert(throws([] { eval("x + 1"); }));  // no row here: column refs not allowed
    assert(throws([] { eval("1 / 0"); }));
    assert(throws([] { eval("9223372036854775807 + 1"); }));
    assert(throws([] { eval("-9223372036854775808 / -1"); }));
    assert(throws([] { eval("-(-9223372036854775808)"); }));
}

// ---- End to end ----

ExecResult run(Database& db, const std::string& sql) {
    auto stmts = parse_sql(sql);
    assert(stmts.size() == 1);
    return execute_statement(stmts[0], db);
}

void test_sql_end_to_end() {
    auto path = temp_db_path("sql");
    Database db(path);
    run(db, "CREATE TABLE users (id INT, name TEXT, active BOOL)");
    assert(run(db, "INSERT INTO users VALUES (1, 'alice smith', true), (2, 'bob', false), "
                   "(3, 'o''brien', true)").rows_affected == 3);
    // Column list in a different order.
    run(db, "INSERT INTO users (name, active, id) VALUES ('dave', false, 4)");

    auto all = run(db, "SELECT * FROM users");
    assert(all.rows.size() == 4);
    assert((all.column_names == std::vector<std::string>{"id", "name", "active"}));
    assert(all.rows[0][1] == Value{std::string("alice smith")});  // spaces work now
    assert(all.rows[2][1] == Value{std::string("o'brien")});
    assert(all.rows[3] == (Tuple{int64_t{4}, std::string("dave"), false}));

    auto some = run(db, "SELECT name, id * 10 FROM users WHERE active AND id > 1");
    assert(some.rows.size() == 1);
    assert(some.rows[0] == (Tuple{std::string("o'brien"), int64_t{30}}));
    assert((some.column_names == std::vector<std::string>{"name", "(id * 10)"}));

    assert(run(db, "DELETE FROM users WHERE NOT active").rows_affected == 2);
    assert(run(db, "SELECT * FROM users").rows.size() == 2);
    assert(run(db, "DELETE FROM users").rows_affected == 2);
    assert(run(db, "SELECT * FROM users").rows.empty());
}

void test_sql_errors_are_caught_before_writing() {
    auto path = temp_db_path("sqlerr");
    Database db(path);
    run(db, "CREATE TABLE t (id INT, s TEXT)");

    assert(throws([&] { run(db, "SELECT * FROM nope"); }));
    assert(throws([&] { run(db, "SELECT nope FROM t"); }));
    assert(throws([&] { run(db, "SELECT * FROM t WHERE id"); }));          // not a bool
    assert(throws([&] { run(db, "SELECT * FROM t WHERE s = 1"); }));       // type mismatch
    assert(throws([&] { run(db, "INSERT INTO t VALUES (1)"); }));          // too few values
    assert(throws([&] { run(db, "INSERT INTO t VALUES ('x', 'y')"); }));   // wrong type
    assert(throws([&] { run(db, "INSERT INTO t VALUES (id, 'y')"); }));    // column ref
    assert(throws([&] { run(db, "INSERT INTO t (id) VALUES (1)"); }));     // missing column
    assert(throws([&] { run(db, "INSERT INTO t (id, id) VALUES (1, 2)"); }));
    assert(throws([&] { run(db, "INSERT INTO __tables VALUES ('x', 1)"); }));
    assert(throws([&] { run(db, "DELETE FROM t WHERE 1 / 0 = 1"); }) == false);  // no rows: fine

    // Row 3 is bad, so rows 1 and 2 must not be inserted either.
    assert(throws([&] { run(db, "INSERT INTO t VALUES (1, 'a'), (2, 'b'), (3, 4)"); }));
    assert(run(db, "SELECT * FROM t").rows.empty());

    // Type errors are found even though the table is empty.
    assert(throws([&] { run(db, "DELETE FROM t WHERE s > 5"); }));
}

}  // namespace

int main() {
    test_lexer_basics();
    test_lexer_errors();
    test_precedence();
    test_statements();
    test_syntax_errors();
    test_evaluation();
    test_type_and_runtime_errors();
    test_sql_end_to_end();
    test_sql_errors_are_caught_before_writing();
    std::cout << "All parser tests passed\n";
    return 0;
}
