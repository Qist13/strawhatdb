// Tests for aggregates (COUNT, SUM, MIN, MAX, AVG), GROUP BY and HAVING.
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

template <typename E = DbError>
bool throws(const std::function<void()>& f) {
    try {
        f();
    } catch (const E&) {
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
Value S(const char* v) { return Value{std::string(v)}; }
Value B(bool v) { return Value{v}; }

void setup(Database& db) {
    run(db, "CREATE TABLE emp (id INT, name TEXT, dept TEXT, salary INT, remote BOOL)");
    run(db, "INSERT INTO emp VALUES (1, 'ann', 'eng', 120, true), (2, 'bo', 'eng', 100, false), "
            "(3, 'cy', 'ops', 80, false), (4, 'di', 'ops', 90, true), (5, 'ed', 'hr', 70, false)");
}

void test_whole_table() {
    Database db(temp_db_path("agg_whole"));
    setup(db);
    assert(rows(db, "SELECT COUNT(*), SUM(salary), MIN(salary), MAX(salary), AVG(salary) "
                    "FROM emp") ==
           (std::vector<Tuple>{{I(5), I(460), I(70), I(120), I(92)}}));  // 460 / 5 = 92
    // MIN / MAX work on every type.
    assert(rows(db, "SELECT MIN(name), MAX(name), MIN(remote), MAX(remote) FROM emp") ==
           (std::vector<Tuple>{{S("ann"), S("ed"), B(false), B(true)}}));
    // Expressions inside and around aggregates; COUNT(expr) counts rows too.
    assert(rows(db, "SELECT SUM(salary * 2) / COUNT(id) + 1 FROM emp") ==
           (std::vector<Tuple>{{I(185)}}));
    // WHERE runs before aggregation.
    assert(rows(db, "SELECT COUNT(*) FROM emp WHERE remote") == (std::vector<Tuple>{{I(2)}}));
    auto r = run(db, "SELECT COUNT(*), SUM(salary) AS total FROM emp");
    assert((r.column_names == std::vector<std::string>{"COUNT(*)", "total"}));
}

// No GROUP BY means one group, even with no rows at all.
void test_empty_input() {
    Database db(temp_db_path("agg_empty"));
    setup(db);
    assert(rows(db, "SELECT COUNT(*), SUM(salary) FROM emp WHERE id > 99") ==
           (std::vector<Tuple>{{I(0), I(0)}}));
    // ...but MIN/MAX/AVG of nothing would be NULL, which we can't represent.
    assert(throws([&] { run(db, "SELECT MIN(salary) FROM emp WHERE id > 99"); }));
    assert(throws([&] { run(db, "SELECT AVG(salary) FROM emp WHERE id > 99"); }));
    // With GROUP BY, no rows means no groups: fine.
    assert(rows(db, "SELECT dept, MIN(salary) FROM emp WHERE id > 99 GROUP BY dept").empty());
}

void test_group_by() {
    Database db(temp_db_path("agg_group"));
    setup(db);
    assert(rows(db, "SELECT dept, COUNT(*), SUM(salary) FROM emp GROUP BY dept ORDER BY dept") ==
           (std::vector<Tuple>{{S("eng"), I(2), I(220)},
                               {S("hr"), I(1), I(70)},
                               {S("ops"), I(2), I(170)}}));

    // ORDER BY an aggregate through its alias, then a group key.
    assert(rows(db, "SELECT dept, COUNT(*) AS n FROM emp GROUP BY dept ORDER BY n DESC, dept") ==
           (std::vector<Tuple>{{S("eng"), I(2)}, {S("ops"), I(2)}, {S("hr"), I(1)}}));
    // ORDER BY an aggregate that isn't selected.
    assert(rows(db, "SELECT dept FROM emp GROUP BY dept ORDER BY MAX(salary)") ==
           (std::vector<Tuple>{{S("hr")}, {S("ops")}, {S("eng")}}));

    // Several keys, and an expression as a key (matched by its text).
    assert(rows(db, "SELECT dept, remote, COUNT(*) FROM emp GROUP BY dept, remote "
                    "ORDER BY dept, remote").size() == 5);
    assert(rows(db, "SELECT salary / 50, COUNT(*) FROM emp GROUP BY salary / 50 "
                    "ORDER BY salary / 50") ==
           (std::vector<Tuple>{{I(1), I(3)}, {I(2), I(2)}}));
    // Expressions over keys and aggregates are fine.
    assert(rows(db, "SELECT dept = 'eng', COUNT(*) * 10 FROM emp GROUP BY dept ORDER BY dept") ==
           (std::vector<Tuple>{{B(true), I(20)}, {B(false), I(10)}, {B(false), I(20)}}));
}

void test_having() {
    Database db(temp_db_path("agg_having"));
    setup(db);
    assert(rows(db, "SELECT dept FROM emp GROUP BY dept HAVING COUNT(*) > 1 ORDER BY dept") ==
           (std::vector<Tuple>{{S("eng")}, {S("ops")}}));
    // HAVING can use an aggregate that isn't in the SELECT list, and group keys.
    assert(rows(db, "SELECT dept FROM emp GROUP BY dept HAVING SUM(salary) > 100 AND dept != 'eng'") ==
           (std::vector<Tuple>{{S("ops")}}));
    // WHERE filters rows first, HAVING filters groups after.
    assert(rows(db, "SELECT dept, COUNT(*) FROM emp WHERE salary > 85 GROUP BY dept "
                    "HAVING COUNT(*) = 1") ==
           (std::vector<Tuple>{{S("ops"), I(1)}}));
    // HAVING without GROUP BY: the one whole-table group passes or not.
    assert(rows(db, "SELECT COUNT(*) FROM emp HAVING COUNT(*) > 100").empty());
}

void test_join_and_index() {
    Database db(temp_db_path("agg_join"));
    setup(db);
    run(db, "CREATE TABLE sales (emp_id INT, amount INT)");
    run(db, "INSERT INTO sales VALUES (1, 10), (1, 20), (2, 5), (3, 7), (1, 1)");
    // Qualified in GROUP BY, unqualified in SELECT (and vice versa).
    assert(rows(db, "SELECT name, COUNT(*), SUM(s.amount) FROM emp e JOIN sales s "
                    "ON e.id = s.emp_id GROUP BY e.name ORDER BY e.name") ==
           (std::vector<Tuple>{{S("ann"), I(3), I(31)}, {S("bo"), I(1), I(5)},
                               {S("cy"), I(1), I(7)}}));

    run(db, "CREATE INDEX sales_emp ON sales (emp_id)");
    assert(rows(db, "SELECT SUM(amount) FROM sales WHERE emp_id = 1") ==
           (std::vector<Tuple>{{I(31)}}));
}

void test_explain() {
    Database db(temp_db_path("agg_explain"));
    setup(db);
    std::vector<std::string> lines;
    for (const Tuple& t : rows(db, "EXPLAIN SELECT dept, COUNT(*) FROM emp WHERE salary > 75 "
                                   "GROUP BY dept HAVING COUNT(*) > 1 ORDER BY SUM(salary)")) {
        lines.push_back(std::get<std::string>(t[0]));
    }
    std::vector<std::string> expected = {
        "Projection dept, COUNT(*)",
        "  Sort SUM(salary)",
        "    Filter (COUNT(*) > 1)",
        "      Aggregate COUNT(*), SUM(salary) GROUP BY dept",
        "        Filter (salary > 75)",
        "          SeqScan emp",
    };
    assert(lines == expected);
}

void test_errors() {
    Database db(temp_db_path("agg_errors"));
    setup(db);
    // A column that's neither a group key nor inside an aggregate.
    assert(throws([&] { run(db, "SELECT name, COUNT(*) FROM emp GROUP BY dept"); }));
    assert(throws([&] { run(db, "SELECT name, COUNT(*) FROM emp"); }));
    assert(throws([&] { run(db, "SELECT dept FROM emp GROUP BY dept ORDER BY salary"); }));
    assert(throws([&] { run(db, "SELECT * FROM emp GROUP BY dept"); }));
    // Aggregates where there's no group.
    assert(throws([&] { run(db, "SELECT * FROM emp WHERE COUNT(*) > 1"); }));
    assert(throws([&] { run(db, "SELECT dept FROM emp GROUP BY COUNT(*)"); }));
    assert(throws([&] { run(db, "SELECT SUM(COUNT(*)) FROM emp"); }));
    assert(throws([&] { run(db, "UPDATE emp SET salary = MAX(salary)"); }));
    assert(throws([&] { run(db, "INSERT INTO emp VALUES (COUNT(*), 'x', 'y', 1, true)"); }));
    // Types.
    assert(throws([&] { run(db, "SELECT SUM(name) FROM emp"); }));
    assert(throws([&] { run(db, "SELECT AVG(remote) FROM emp"); }));
    assert(throws([&] { run(db, "SELECT dept FROM emp GROUP BY dept HAVING SUM(salary)"); }));
    // Overflow is caught, not wrapped.
    run(db, "CREATE TABLE big (n INT)");
    run(db, "INSERT INTO big VALUES (9223372036854775807), (1)");
    assert(throws([&] { run(db, "SELECT SUM(n) FROM big"); }));
    // Syntax.
    assert(throws<ParseError>([&] { parse_sql("SELECT SUM(*) FROM emp"); }));
    assert(throws<ParseError>([&] { parse_sql("SELECT COUNT() FROM emp"); }));
    assert(throws<ParseError>([&] { parse_sql("SELECT nope(1) FROM emp"); }));
    assert(throws<ParseError>([&] { parse_sql("SELECT dept FROM emp GROUP dept"); }));
}

}  // namespace

int main() {
    test_whole_table();
    test_empty_input();
    test_group_by();
    test_having();
    test_join_and_index();
    test_explain();
    test_errors();
    std::cout << "All aggregate tests passed\n";
    return 0;
}
