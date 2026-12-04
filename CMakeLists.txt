cmake_minimum_required(VERSION 3.16)
project(strawhatdb CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_compile_options(-Wall -Wextra -Wpedantic)

# Everything except main(), so tests can link against it too.
add_library(strawhat_core
    src/btree.cpp
    src/buffer_pool.cpp
    src/catalog.cpp
    src/database.cpp
    src/disk_manager.cpp
    src/expression.cpp
    src/lexer.cpp
    src/operators.cpp
    src/parser.cpp
    src/planner.cpp
    src/slotted_page.cpp
    src/statement.cpp
    src/table_heap.cpp
    src/tuple.cpp
    src/value.cpp
)
target_include_directories(strawhat_core PUBLIC src)

add_executable(strawhatdb src/main.cpp)
target_link_libraries(strawhatdb PRIVATE strawhat_core)

# Tests: build, then run `ctest --test-dir build`
enable_testing()

add_executable(buffer_pool_test tests/buffer_pool_test.cpp)
target_link_libraries(buffer_pool_test PRIVATE strawhat_core)
add_test(NAME buffer_pool_test COMMAND buffer_pool_test)

add_executable(slotted_page_test tests/slotted_page_test.cpp)
target_link_libraries(slotted_page_test PRIVATE strawhat_core)
add_test(NAME slotted_page_test COMMAND slotted_page_test)

add_executable(catalog_test tests/catalog_test.cpp)
target_link_libraries(catalog_test PRIVATE strawhat_core)
add_test(NAME catalog_test COMMAND catalog_test)

add_executable(parser_test tests/parser_test.cpp)
target_link_libraries(parser_test PRIVATE strawhat_core)
add_test(NAME parser_test COMMAND parser_test)

add_executable(executor_test tests/executor_test.cpp)
target_link_libraries(executor_test PRIVATE strawhat_core)
add_test(NAME executor_test COMMAND executor_test)

add_executable(btree_test tests/btree_test.cpp)
target_link_libraries(btree_test PRIVATE strawhat_core)
add_test(NAME btree_test COMMAND btree_test)

add_executable(index_test tests/index_test.cpp)
target_link_libraries(index_test PRIVATE strawhat_core)
add_test(NAME index_test COMMAND index_test)

add_executable(update_test tests/update_test.cpp)
target_link_libraries(update_test PRIVATE strawhat_core)
add_test(NAME update_test COMMAND update_test)

add_executable(aggregate_test tests/aggregate_test.cpp)
target_link_libraries(aggregate_test PRIVATE strawhat_core)
add_test(NAME aggregate_test COMMAND aggregate_test)
