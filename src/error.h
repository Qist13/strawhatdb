#pragma once

#include <stdexcept>

// An error caused by what the user asked for (unknown table, wrong type,
// bad syntax...). The REPL prints it and keeps going.
//
// Anything else derived from std::runtime_error (I/O failure, corrupt file)
// is treated as fatal.
class DbError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};
