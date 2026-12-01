#pragma once

#include <string>
#include <vector>

#include "ast.h"
#include "lexer.h"

// Parses one or more SQL statements separated by ';' (a trailing ';' is
// optional). Throws ParseError.
std::vector<Statement> parse_sql(const std::string& input);

// Parses a single expression (for tests). Throws ParseError.
ExprPtr parse_expression(const std::string& input);
