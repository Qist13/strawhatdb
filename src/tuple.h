#pragma once

#include <span>
#include <vector>

#include "schema.h"
#include "value.h"

// A row: one value per column, in schema order.
using Tuple = std::vector<Value>;

// Encodes a tuple according to its schema. Each column, in order:
//   int   8 bytes
//   bool  1 byte (0 or 1)
//   text  u16 length + bytes
// The schema isn't stored in the row; you need it to decode.
//
// Throws DbError if the tuple doesn't match the schema.
std::vector<char> serialize_tuple(const Schema& schema, const Tuple& tuple);

// Throws std::runtime_error if the bytes don't decode under the schema.
Tuple deserialize_tuple(const Schema& schema, std::span<const char> bytes);
