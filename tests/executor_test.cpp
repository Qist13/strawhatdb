// Tests for the planner and operators: joins, ORDER BY, LIMIT, EXPLAIN.
#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <functional>
#include <iostream>
#include <string>

#include "database.h"
#include "parser.h"
#include "statement.h"

namespace {

std::string temp_db_path(const char* name) {
    std::string path = std::string("/tmp/strawhatdb_test_") + name + ".db";
    std::remove(path.c_str());
    return path;
}

bool throws(const std::function<void()>& f) {
    try {
        f();
    } catch (const DbError&) {
        return true;
    }
    return false;
}

ExecResult run(Database& db, const std::string& sql) {
    auto stmts = parse_sql(sql);
    assert(stmts.size() == 1);
    return execute_statement(stmts[0], db);
}

Value I(int64_t v) { return Value{v}; }
Value S(const char* v) { return Value{std::string(v)}; }

// A small schema shared by most tests.
void setup(Database& db) {
    run(db, "CREATE TABLE users (id INT, name TEXT, age INT)");
    run(db, "CREATE TABLE posts (id INT, user_id INT, title TEXT)");
    run(db, "INSERT INTO users VALUES (1, 'alice', 30), (2, 'bob', 25), (3, 'carol', 35), "
            "(4, 'dave', 25)");
    run(db, "INSERT INTO posts VALUES (10, 1, 'hello'), (11, 1, 'again'), (12, 3, 'hi'), "
            "(13, 9, 'orphan')");
}

void test_order_by() {
    Database db(temp_db_path("order"));
    setup(db);

    auto r = run(db, "SELECT name FROM users ORDER BY age DESC");
    assert(r.rows.size() == 4);
    assert(r.rows[0][0] == S("carol") && r.rows[1][0] == S("alice"));
    // bob and dave tie on age; stable sort keeps their table order.
    assert(r.rows[2][0] == S("bob") && r.rows[3][0] == S("dave"));

    // Multiple keys: age ascending, then name descending.
    r = run(db, "SELECT name FROM users ORDER BY age, name DESC");
    assert(r.rows[0][0] == S("dave") && r.rows[1][0] == S("bob"));

    // ORDER BY a column that isn't selected.
    r = run(db, "SELECT name FROM users ORDER BY id DESC");
    assert(r.rows[0][0] == S("dave"));

    // ORDER BY a SELECT alias.
    r = run(db, "SELECT name, age * 2 AS double_age FROM users ORDER BY double_age");
    assert((r.column_names == std::vector<std::string>{"name", "double_age"}));
    assert(r.rows[3] == (Tuple{S("carol"), I(70)}));
}

void test_limit_offset() {
    Database db(temp_db_path("limit"));
    setup(db);

    auto r = run(db, "SELECT id FROM users ORDER BY id LIMIT 2");
    assert(r.rows.size() == 2 && r.rows[0][0] == I(1) && r.rows[1][0] == I(2));

    r = run(db, "SELECT id FROM users ORDER BY id LIMIT 2 OFFSET 1");
    assert(r.rows.size() == 2 && r.rows[0][0] == I(2) && r.rows[1][0] == I(3));

    assert(run(db, "SELECT id FROM users LIMIT 0").rows.empty());
    assert(run(db, "SELECT id FROM users LIMIT 10 OFFSET 3").rows.size() == 1);
    assert(run(db, "SELECT id FROM users LIMIT 10 OFFSET 99").rows.empty());
}

void test_join() {
    Database db(temp_db_path("join"));
    setup(db);

    auto r = run(db,
                 "SELECT u.name, p.title FROM users u JOIN posts p ON u.id = p.user_id "
                 "ORDER BY p.id");
    assert((r.column_names == std::vector<std::string>{"name", "title"}));
    assert(r.rows.size() == 3);  // the orphan post (user 9) has no match
    assert(r.rows[0] == (Tuple{S("alice"), S("hello")}));
    assert(r.rows[1] == (Tuple{S("alice"), S("again")}));
    assert(r.rows[2] == (Tuple{S("carol"), S("hi")}));

    // Unambiguous columns don't need a qualifier.
    r = run(db, "SELECT name, title FROM users JOIN posts ON users.id = user_id WHERE age > 31");
    assert(r.rows.size() == 1 && r.rows[0] == (Tuple{S("carol"), S("hi")}));

    // Cross join: every pair.
    assert(run(db, "SELECT * FROM users, posts").rows.size() == 16);
    assert(run(db, "SELECT * FROM users, posts").column_names.size() == 6);

    // Self join with aliases: pairs of users with the same age.
    r = run(db,
            "SELECT a.name, b.name FROM users a JOIN users b "
            "ON a.age = b.age AND a.id < b.id");
    assert(r.rows.size() == 1 && r.rows[0] == (Tuple{S("bob"), S("dave")}));
}

void test_join_errors() {
    Database db(temp_db_path("joinerr"));
    setup(db);
    // `id` is in both tables.
    assert(throws([&] { run(db, "SELECT id FROM users JOIN posts ON users.id = user_id"); }));
    // Same table twice without aliases.
    assert(throws([&] { run(db, "SELECT * FROM users JOIN users ON 1 = 1"); }));
    // ON must be a bool.
    assert(throws([&] { run(db, "SELECT * FROM users JOIN posts ON users.id"); }));
    // Unknown alias.
    assert(throws([&] { run(db, "SELECT x.name FROM users u"); }));
    // After aliasing, the original name no longer works.
    assert(throws([&] { run(db, "SELECT users.name FROM users u"); }));
}

void test_explain() {
    Database db(temp_db_path("explain"));
    setup(db);
    auto r = run(db,
                 "EXPLAIN SELECT u.name FROM users u JOIN posts p ON u.id = p.user_id "
                 "WHERE u.age > 20 ORDER BY u.name LIMIT 5");
    std::vector<std::string> lines;
    for (const Tuple& t : r.rows) lines.push_back(std::get<std::string>(t[0]));
    std::vector<std::string> expected = {
        "Limit 5",
        "  Projection u.name",
        "    Sort u.name",
        "      Filter (u.age > 20)",
        "        NestedLoopJoin ON (u.id = p.user_id)",
        "          SeqScan users AS u",
        "          SeqScan posts AS p",
    };
    assert(lines == expected);

    // SELECT * with no clauses is just a scan.
    r = run(db, "EXPLAIN SELECT * FROM users");
    assert(r.rows.size() == 1 && std::get<std::string>(r.rows[0][0]) == "SeqScan users");
}

// LIMIT stops pulling rows, so an error later in the table is never hit.
void test_limit_stops_early() {
    Database db(temp_db_path("early"));
    run(db, "CREATE TABLE t (n INT)");
    run(db, "INSERT INTO t VALUES (1), (2), (0)");
    // 10 / n fails on the third row, but LIMIT 2 stops before reaching it.
    auto r = run(db, "SELECT 10 / n FROM t LIMIT 2");
    assert(r.rows.size() == 2);
    assert(throws([&] { run(db, "SELECT 10 / n FROM t"); }));
}

void test_delete_uses_plan() {
    Database db(temp_db_path("delete"));
    setup(db);
    assert(run(db, "DELETE FROM users WHERE age = 25").rows_affected == 2);
    auto r = run(db, "SELECT name FROM users ORDER BY name");
    assert(r.rows.size() == 2 && r.rows[0][0] == S("alice") && r.rows[1][0] == S("carol"));
}

}  // namespace

int main() {
    test_order_by();
    test_limit_offset();
    test_join();
    test_join_errors();
    test_explain();
    test_limit_stops_early();
    test_delete_uses_plan();
    std::cout << "All executor tests passed\n";
    return 0;
}
