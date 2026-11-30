#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

// The hardcoded schema (id, username, email). The catalog (step 7) will
// replace this with schemas defined by CREATE TABLE.
constexpr std::size_t COLUMN_USERNAME_SIZE = 32;
constexpr std::size_t COLUMN_EMAIL_SIZE = 255;

struct Row {
    uint32_t id = 0;
    std::string username;
    std::string email;

    bool operator==(const Row&) const = default;
};

// Variable-length encoding: strings are stored with a length prefix, so a
// row takes only as many bytes as its data:
//
//   [id: u32][username_len: u16][username bytes][email_len: u16][email bytes]
std::vector<char> serialize_row(const Row& row);

// Throws std::runtime_error if the bytes aren't a well-formed row.
Row deserialize_row(std::span<const char> bytes);
