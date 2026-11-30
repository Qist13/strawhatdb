// Tests for tuple encoding, table heaps, the catalog, and persistence.
#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <functional>
#include <iostream>
#include <string>

#include "database.h"
#include "error.h"
#include "tuple.h"

namespace {

std::string temp_db_path(const char* name) {
    std::string path = std::string("/tmp/strawhatdb_test_") + name + ".db";
    std::remove(path.c_str());
    return path;
}

bool throws_db_error(const std::function<void()>& f) {
    try {
        f();
    } catch (const DbError&) {
        return true;
    }
    return false;
}

const Schema USERS{{
    {"id", ColumnType::Int},
    {"name", ColumnType::Text},
    {"active", ColumnType::Bool},
}};

std::size_t count_rows(TableInfo& table) {
    std::size_t n = 0;
    TableScan scan(*table.heap);
    while (scan.next()) ++n;
    return n;
}

void test_tuple_round_trip() {
    Tuple t{int64_t{-42}, std::string("alice"), true};
    auto bytes = serialize_tuple(USERS, t);
    assert(bytes.size() == 8 + (2 + 5) + 1);
    assert(deserialize_tuple(USERS, bytes) == t);

    Tuple empty_text{int64_t{0}, std::string(""), false};
    assert(deserialize_tuple(USERS, serialize_tuple(USERS, empty_text)) == empty_text);
}

void test_tuple_rejects_mismatches() {
    // Wrong number of values.
    assert(throws_db_error([] { serialize_tuple(USERS, {int64_t{1}}); }));
    // Wrong type in a column.
    assert(throws_db_error(
        [] { serialize_tuple(USERS, {std::string("1"), std::string("a"), true}); }));
    // Corrupt bytes.
    auto bytes = serialize_tuple(USERS, {int64_t{1}, std::string("bob"), true});
    bytes.pop_back();
    bool threw = false;
    try {
        deserialize_tuple(USERS, bytes);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    assert(threw);
}

void test_parse_value() {
    assert(parse_value("123", ColumnType::Int) == Value{int64_t{123}});
    assert(parse_value("-5", ColumnType::Int) == Value{int64_t{-5}});
    assert(parse_value("true", ColumnType::Bool) == Value{true});
    assert(parse_value("hi", ColumnType::Text) == Value{std::string("hi")});
    assert(throws_db_error([] { parse_value("12x", ColumnType::Int); }));
    assert(throws_db_error([] { parse_value("99999999999999999999", ColumnType::Int); }));
    assert(throws_db_error([] { parse_value("yes", ColumnType::Bool); }));
}

void test_create_table_validation() {
    auto path = temp_db_path("validate");
    Database db(path);
    Catalog& c = db.catalog();

    c.create_table("users", USERS);
    assert(throws_db_error([&] { c.create_table("users", USERS); }));          // duplicate
    assert(throws_db_error([&] { c.create_table("t", Schema{}); }));           // no columns
    assert(throws_db_error([&] { c.create_table("1abc", USERS); }));           // bad name
    assert(throws_db_error([&] { c.create_table("a-b", USERS); }));            // bad name
    assert(throws_db_error([&] { c.create_table("__mine", USERS); }));         // reserved
    assert(throws_db_error([&] { c.create_table(std::string(65, 'x'), USERS); }));  // too long
    assert(throws_db_error([&] {
        c.create_table("dup", Schema{{{"a", ColumnType::Int}, {"a", ColumnType::Text}}});
    }));

    // None of the failed attempts should have left anything behind.
    assert(c.user_tables().size() == 1);
    assert(c.find_table("users") != nullptr);
    assert(c.find_table("dup") == nullptr);
}

// Schemas and data survive a close and reopen.
void test_catalog_persists() {
    auto path = temp_db_path("persist");
    Schema notes{{{"text", ColumnType::Text}}};
    {
        Database db(path);
        TableInfo& users = db.catalog().create_table("users", USERS);
        db.catalog().create_table("notes", notes);
        users.heap->insert(serialize_tuple(USERS, {int64_t{1}, std::string("alice"), true}));
        db.close();
    }
    Database db(path);
    auto tables = db.catalog().user_tables();
    assert(tables.size() == 2);
    assert(tables[0]->name == "notes" && tables[1]->name == "users");  // sorted

    TableInfo* users = db.catalog().find_table("users");
    assert(users && users->schema == USERS);
    assert(db.catalog().find_table("notes")->schema == notes);

    TableScan scan(*users->heap);
    auto row = scan.next();
    assert(row);
    assert(deserialize_tuple(USERS, row->second) ==
           (Tuple{int64_t{1}, std::string("alice"), true}));
    assert(!scan.next());
}

// Two tables growing at the same time get interleaved pages in the file;
// each table's page list must still only contain its own rows.
void test_interleaved_tables_stay_separate() {
    auto path = temp_db_path("interleave");
    Schema s{{{"n", ColumnType::Int}, {"pad", ColumnType::Text}}};
    std::string pad(200, 'p');  // ~20 rows per page, so many pages each
    {
        Database db(path, 8);  // small pool: forces eviction too
        TableInfo& a = db.catalog().create_table("a", s);
        TableInfo& b = db.catalog().create_table("b", s);
        for (int64_t i = 0; i < 500; ++i) {
            a.heap->insert(serialize_tuple(s, {i, pad}));
            b.heap->insert(serialize_tuple(s, {i + 100000, pad}));
        }
        db.close();
    }
    Database db(path, 8);
    for (auto [name, base] : {std::pair{"a", int64_t{0}}, std::pair{"b", int64_t{100000}}}) {
        TableInfo* t = db.catalog().find_table(name);
        TableScan scan(*t->heap);
        int64_t expected = base;
        while (auto row = scan.next()) {
            assert(std::get<int64_t>(deserialize_tuple(s, row->second)[0]) == expected++);
        }
        assert(expected == base + 500);
    }
}

// The catalog is just data in system tables, readable like any table.
void test_system_tables_are_readable() {
    auto path = temp_db_path("system");
    Database db(path);
    db.catalog().create_table("users", USERS);

    TableInfo* tables = db.catalog().find_table("__tables");
    TableInfo* columns = db.catalog().find_table("__columns");
    assert(tables && tables->is_system);
    assert(columns && columns->is_system);
    assert(count_rows(*tables) == 1);
    assert(count_rows(*columns) == 3);
    // System tables don't show up as user tables.
    assert(db.catalog().user_tables().size() == 1);
}

}  // namespace

int main() {
    test_tuple_round_trip();
    test_tuple_rejects_mismatches();
    test_parse_value();
    test_create_table_validation();
    test_catalog_persists();
    test_interleaved_tables_stay_separate();
    test_system_tables_are_readable();
    std::cout << "All catalog tests passed\n";
    return 0;
}
