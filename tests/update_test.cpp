// Tests for UPDATE: SET semantics, WHERE, index maintenance, rows that move,
// and all-or-nothing errors.
#undef NDEBUG
#include <algorithm>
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

std::vector<Tuple> rows(Database& db, const std::string& sql) { return run(db, sql).rows; }

Value I(int64_t v) { return Value{v}; }
Value S(const std::string& v) { return Value{v}; }

void setup(Database& db) {
    run(db, "CREATE TABLE users (id INT, name TEXT, age INT, active BOOL)");
    run(db, "INSERT INTO users VALUES (1, 'alice', 30, true), (2, 'bob', 25, false), "
            "(3, 'carol', 35, true), (4, 'dave', 25, true)");
}

void test_basic_update() {
    Database db(temp_db_path("upd_basic"));
    setup(db);
    assert(run(db, "UPDATE users SET age = age + 1 WHERE age = 25").rows_affected == 2);
    assert(rows(db, "SELECT age FROM users ORDER BY id") ==
           (std::vector<Tuple>{{I(30)}, {I(26)}, {I(35)}, {I(26)}}));

    // Several columns at once; no WHERE means every row.
    assert(run(db, "UPDATE users SET active = NOT active, name = 'x'").rows_affected == 4);
    assert(rows(db, "SELECT name, active FROM users WHERE id = 2") ==
           (std::vector<Tuple>{{S("x"), Value{true}}}));

    assert(run(db, "UPDATE users SET age = 0 WHERE id = 99").rows_affected == 0);
}

// Every SET reads the old row, so this swaps instead of copying.
void test_set_reads_old_values() {
    Database db(temp_db_path("upd_swap"));
    run(db, "CREATE TABLE t (a INT, b INT)");
    run(db, "INSERT INTO t VALUES (1, 2)");
    run(db, "UPDATE t SET a = b, b = a");
    assert(rows(db, "SELECT a, b FROM t") == (std::vector<Tuple>{{I(2), I(1)}}));
}

// Updating the indexed column, while the index picks the rows: without
// "find all rows first", moved rows would be found again and again.
void test_update_indexed_column() {
    Database db(temp_db_path("upd_index"));
    run(db, "CREATE TABLE t (k INT, v TEXT)");
    std::string values;
    for (int i = 0; i < 500; ++i) {
        values += (i ? ", (" : "(") + std::to_string(i) + ", 'v" + std::to_string(i) + "')";
    }
    run(db, "INSERT INTO t VALUES " + values);
    run(db, "CREATE INDEX t_k ON t (k)");

    assert(run(db, "EXPLAIN SELECT * FROM t WHERE k >= 100").rows.back()[0] ==
           S("  IndexScan t USING t_k (k >= 100)"));
    // Each row moves 1000 higher, i.e. still inside the scanned range.
    assert(run(db, "UPDATE t SET k = k + 1000 WHERE k >= 100").rows_affected == 400);

    assert(db.catalog().find_index("t_k")->tree->check() == 500);
    assert(rows(db, "SELECT * FROM t WHERE k >= 100 AND k < 1000").empty());
    assert(rows(db, "SELECT v FROM t WHERE k = 1250") == (std::vector<Tuple>{{S("v250")}}));
    assert(rows(db, "SELECT * FROM t WHERE k >= 1000").size() == 400);
    assert(rows(db, "SELECT * FROM t WHERE k < 100").size() == 100);
}

// Growing TEXT values until rows no longer fit in their page: they move to
// new pages (new RIDs), and the index must follow them.
void test_rows_that_move() {
    Database db(temp_db_path("upd_move"));
    run(db, "CREATE TABLE t (id INT, s TEXT)");
    std::string values;
    for (int i = 0; i < 200; ++i) values += (i ? ", (" : "(") + std::to_string(i) + ", 'x')";
    run(db, "INSERT INTO t VALUES " + values);
    run(db, "CREATE INDEX t_id ON t (id)");

    std::string big(500, 'y');
    assert(run(db, "UPDATE t SET s = '" + big + "'").rows_affected == 200);
    assert(db.catalog().find_index("t_id")->tree->check() == 200);
    for (int id : {0, 57, 199}) {
        auto r = rows(db, "SELECT s FROM t WHERE id = " + std::to_string(id));
        assert(r.size() == 1 && r[0][0] == S(big));
    }
    assert(rows(db, "SELECT * FROM t").size() == 200);

    // And shrink back again (in place this time).
    run(db, "UPDATE t SET s = 'z' WHERE id < 100");
    assert(rows(db, "SELECT * FROM t WHERE s = 'z'").size() == 100);
    assert(db.catalog().find_index("t_id")->tree->check() == 200);
}

void test_errors_change_nothing() {
    Database db(temp_db_path("upd_err"));
    setup(db);
    assert(throws([&] { run(db, "UPDATE users SET nope = 1"); }));
    assert(throws([&] { run(db, "UPDATE users SET age = 'old'"); }));
    assert(throws([&] { run(db, "UPDATE users SET age = 1, age = 2"); }));
    assert(throws([&] { run(db, "UPDATE users SET age = 1 WHERE age"); }));
    assert(throws([&] { run(db, "UPDATE users SET age = nope"); }));
    assert(throws([&] { run(db, "UPDATE nope SET a = 1"); }));
    assert(throws([&] { run(db, "UPDATE __tables SET first_page = 1"); }));

    // Fails on carol (35 - 35 = 0), after alice and bob were computed:
    // nobody may be updated.
    assert(throws([&] { run(db, "UPDATE users SET age = 100 / (age - 35)"); }));
    assert(rows(db, "SELECT age FROM users ORDER BY id") ==
           (std::vector<Tuple>{{I(30)}, {I(25)}, {I(35)}, {I(25)}}));
}

void test_persistence() {
    std::string path = temp_db_path("upd_persist");
    {
        Database db(path);
        setup(db);
        run(db, "UPDATE users SET name = 'alice smith' WHERE id = 1");
    }
    Database db(path);
    assert(rows(db, "SELECT name FROM users WHERE id = 1") ==
           (std::vector<Tuple>{{S("alice smith")}}));
}

}  // namespace

int main() {
    test_basic_update();
    test_set_reads_old_values();
    test_update_indexed_column();
    test_rows_that_move();
    test_errors_change_nothing();
    test_persistence();
    std::cout << "All update tests passed\n";
    return 0;
}
