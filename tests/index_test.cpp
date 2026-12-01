// Tests for CREATE INDEX, index maintenance, and the planner choosing an
// IndexScan. The key check: every query gives the same rows with or
// without an index.
#undef NDEBUG
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <fstream>
#include <functional>
#include <iostream>
#include <random>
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

std::vector<std::string> plan(Database& db, const std::string& select) {
    std::vector<std::string> lines;
    for (const Tuple& t : run(db, "EXPLAIN " + select).rows) {
        lines.push_back(std::get<std::string>(t[0]));
    }
    return lines;
}

// The scan is always the last line of a single-table plan (minus indent).
std::string scan_of(Database& db, const std::string& select) {
    std::string last = plan(db, select).back();
    return last.substr(last.find_first_not_of(' '));
}

std::vector<Tuple> sorted_rows(Database& db, const std::string& sql) {
    auto rows = run(db, sql).rows;
    std::sort(rows.begin(), rows.end());
    return rows;
}

// Index entries must match the table exactly.
void check_index(Database& db, const char* index, std::size_t expected_rows) {
    assert(db.catalog().find_index(index)->tree->check() == expected_rows);
}

void fill_users(Database& db, int n) {
    run(db, "CREATE TABLE users (id INT, name TEXT, age INT)");
    std::string sql = "INSERT INTO users VALUES ";
    for (int i = 1; i <= n; ++i) {
        if (i > 1) sql += ", ";
        sql += "(" + std::to_string(i) + ", 'user" + std::to_string(i) + "', " +
               std::to_string(20 + i % 7) + ")";
    }
    run(db, sql);
}

void test_planner_picks_index() {
    Database db(temp_db_path("idx_plan"));
    fill_users(db, 50);
    assert(scan_of(db, "SELECT * FROM users WHERE id = 5") == "SeqScan users");  // no index yet

    run(db, "CREATE INDEX users_id ON users (id)");
    assert(scan_of(db, "SELECT * FROM users WHERE id = 5") ==
           "IndexScan users USING users_id (id = 5)");
    // Ranges, flipped comparisons, constant expressions, and intersections.
    assert(scan_of(db, "SELECT * FROM users WHERE id > 40") ==
           "IndexScan users USING users_id (id >= 41)");
    assert(scan_of(db, "SELECT * FROM users WHERE 10 >= id") ==
           "IndexScan users USING users_id (id <= 10)");
    assert(scan_of(db, "SELECT * FROM users WHERE id >= 2 * 5 AND id < 20 AND age > 21") ==
           "IndexScan users USING users_id (id >= 10 AND id <= 19)");
    assert(scan_of(db, "SELECT * FROM users WHERE id > 9 AND id < 3") ==
           "IndexScan users USING users_id (no rows)");
    // The whole WHERE still runs above the scan.
    auto lines = plan(db, "SELECT name FROM users WHERE id = 5");
    assert((lines == std::vector<std::string>{"Projection name", "  Filter (id = 5)",
                                              "    IndexScan users USING users_id (id = 5)"}));

    // Conditions an index can't help with.
    assert(scan_of(db, "SELECT * FROM users WHERE id != 5") == "SeqScan users");
    assert(scan_of(db, "SELECT * FROM users WHERE id = 5 OR id = 6") == "SeqScan users");
    assert(scan_of(db, "SELECT * FROM users WHERE id = age") == "SeqScan users");
    assert(scan_of(db, "SELECT * FROM users WHERE age = 21") == "SeqScan users");
    assert(scan_of(db, "SELECT * FROM users WHERE id + 1 = 5") == "SeqScan users");
    assert(scan_of(db, "SELECT * FROM users WHERE NOT id = 5") == "SeqScan users");

    // With two indexes, an exact match wins over a range.
    run(db, "CREATE INDEX users_age ON users (age)");
    assert(scan_of(db, "SELECT * FROM users WHERE id > 3 AND age = 22") ==
           "IndexScan users USING users_age (age = 22)");
}

void test_same_results_as_seqscan() {
    Database db(temp_db_path("idx_same"));
    run(db, "CREATE TABLE plain (k INT, v TEXT)");
    run(db, "CREATE TABLE indexed (k INT, v TEXT)");
    run(db, "CREATE INDEX indexed_k ON indexed (k)");

    // Lots of duplicate keys, inserted in random order, enough to split.
    std::mt19937 rng(7);
    for (int batch = 0; batch < 20; ++batch) {
        std::string values;
        for (int i = 0; i < 100; ++i) {
            if (i) values += ", ";
            values += "(" + std::to_string(static_cast<int>(rng() % 300) - 150) + ", 'v" +
                      std::to_string(batch * 100 + i) + "')";
        }
        run(db, "INSERT INTO plain VALUES " + values);
        run(db, "INSERT INTO indexed VALUES " + values);
    }
    check_index(db, "indexed_k", 2000);

    const char* conditions[] = {
        "k = 0",          "k = -150",          "k = 149",         "k = 1000",
        "k > 100",        "k >= 100",          "k < -100",        "k <= -100",
        "k > 10 AND k < 20", "k >= 5 AND k <= 5", "-3 < k AND 3 > k", "k > 5 AND k < 2",
        "k > 9223372036854775807", "k < -9223372036854775807 - 1",
    };
    for (const char* cond : conditions) {
        std::string where = std::string(" WHERE ") + cond;
        assert(scan_of(db, "SELECT * FROM indexed" + where).rfind("IndexScan", 0) == 0);
        assert(sorted_rows(db, "SELECT * FROM indexed" + where) ==
               sorted_rows(db, "SELECT * FROM plain" + where));
    }
}

void test_index_maintenance() {
    Database db(temp_db_path("idx_maint"));
    fill_users(db, 100);
    run(db, "CREATE INDEX users_id ON users (id)");  // built from existing rows
    check_index(db, "users_id", 100);

    run(db, "INSERT INTO users VALUES (500, 'new', 40), (5, 'dup', 41)");
    check_index(db, "users_id", 102);
    assert(run(db, "SELECT name FROM users WHERE id = 500").rows ==
           (std::vector<Tuple>{{std::string("new")}}));
    assert(run(db, "SELECT * FROM users WHERE id = 5").rows.size() == 2);

    // Delete through the index...
    assert(run(db, "DELETE FROM users WHERE id = 5").rows_affected == 2);
    check_index(db, "users_id", 100);
    assert(run(db, "SELECT * FROM users WHERE id = 5").rows.empty());
    // ...and through a scan that the index can't help with.
    assert(run(db, "DELETE FROM users WHERE age = 20").rows_affected == 14);
    check_index(db, "users_id", 86);
    assert(run(db, "SELECT * FROM users WHERE id = 7").rows.empty());   // 7 % 7 == 0: age 20
    assert(run(db, "SELECT * FROM users WHERE id = 8").rows.size() == 1);

    // Range delete: ids 50..100 minus the 7 multiples of 7 already gone, plus 500.
    assert(run(db, "DELETE FROM users WHERE id >= 50").rows_affected == 45);
    check_index(db, "users_id", 41);
    assert(run(db, "DELETE FROM users").rows_affected == 41);
    check_index(db, "users_id", 0);
    assert(run(db, "SELECT * FROM users WHERE id < 1000").rows.empty());
}

void test_errors() {
    Database db(temp_db_path("idx_err"));
    fill_users(db, 3);
    run(db, "CREATE INDEX users_id ON users (id)");
    assert(throws([&] { run(db, "CREATE INDEX users_id ON users (age)"); }));  // name taken
    assert(throws([&] { run(db, "CREATE INDEX i2 ON users (id)"); }));         // already indexed
    assert(throws([&] { run(db, "CREATE INDEX i3 ON users (name)"); }));       // TEXT
    assert(throws([&] { run(db, "CREATE INDEX i4 ON users (nope)"); }));
    assert(throws([&] { run(db, "CREATE INDEX i5 ON nope (id)"); }));
    assert(throws([&] { run(db, "CREATE INDEX i6 ON __tables (first_page)"); }));
    assert(throws([&] { run(db, "CREATE INDEX __x ON users (age)"); }));
    assert(throws([&] { run(db, "CREATE INDEX i7 ON users (id, age)"); }));  // parse error
    // Failed attempts left nothing behind.
    assert(db.catalog().find_table("users")->indexes.size() == 1);
}

void test_persistence() {
    std::string path = temp_db_path("idx_persist");
    {
        Database db(path);
        fill_users(db, 1000);
        run(db, "CREATE INDEX users_id ON users (id)");
    }
    {
        Database db(path);
        assert(scan_of(db, "SELECT * FROM users WHERE id = 777") ==
               "IndexScan users USING users_id (id = 777)");
        assert(run(db, "SELECT name FROM users WHERE id = 777").rows ==
               (std::vector<Tuple>{{std::string("user777")}}));
        check_index(db, "users_id", 1000);
        run(db, "INSERT INTO users VALUES (1001, 'later', 30)");
    }
    {
        Database db(path);
        check_index(db, "users_id", 1001);
        assert(run(db, "SELECT * FROM users WHERE id > 995").rows.size() == 6);
    }
}

void test_join_uses_index() {
    Database db(temp_db_path("idx_join"));
    fill_users(db, 20);
    run(db, "CREATE TABLE posts (id INT, user_id INT, title TEXT)");
    run(db, "INSERT INTO posts VALUES (1, 3, 'a'), (2, 3, 'b'), (3, 4, 'c')");
    run(db, "CREATE INDEX users_id ON users (id)");

    std::string q = "SELECT u.name, p.title FROM users u JOIN posts p ON u.id = p.user_id "
                    "WHERE u.id = 3";
    auto lines = plan(db, q);
    assert(lines[lines.size() - 2] == "      IndexScan users AS u USING users_id (id = 3)");
    assert(run(db, q).rows.size() == 2);
}

// Files from before indexes existed (format v3) are upgraded on open.
void test_upgrade_from_v3() {
    std::string path = temp_db_path("idx_v3");
    {
        Database db(path);
        fill_users(db, 10);
    }
    {
        // Rewrite the header's version field (offset 8) from 4 to 3.
        std::fstream f(path, std::ios::in | std::ios::out | std::ios::binary);
        f.seekp(8);
        uint32_t v3 = 3;
        f.write(reinterpret_cast<const char*>(&v3), sizeof(v3));
    }
    {
        Database db(path);
        assert(run(db, "SELECT * FROM users").rows.size() == 10);
        run(db, "CREATE INDEX users_id ON users (id)");
    }
    {
        Database db(path);
        check_index(db, "users_id", 10);
    }
}

}  // namespace

int main() {
    test_planner_picks_index();
    test_same_results_as_seqscan();
    test_index_maintenance();
    test_errors();
    test_persistence();
    test_join_uses_index();
    test_upgrade_from_v3();
    std::cout << "All index tests passed\n";
    return 0;
}
