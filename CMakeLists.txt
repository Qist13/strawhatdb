cmake_minimum_required(VERSION 3.16)
project(strawhatdb CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_compile_options(-Wall -Wextra -Wpedantic)

add_executable(strawhatdb
    src/main.cpp
    src/pager.cpp
    src/statement.cpp
    src/table.cpp
)
