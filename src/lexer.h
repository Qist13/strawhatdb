#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "error.h"

// A syntax error, with the byte position in the input where it happened,
// so the REPL can point at it.
class ParseError : public DbError {
public:
    ParseError(const std::string& message, std::size_t position)
        : DbError(message), position_(position) {}
    std::size_t position() const { return position_; }

private:
    std::size_t position_;
};

enum class TokenType {
    Keyword,     // SELECT, FROM, ... (text is uppercase)
    Identifier,  // table/column names (text is lowercase)
    Integer,     // 123 (text is the digits)
    String,      // 'it''s' (text is the contents, quotes removed: it's)
    Symbol,      // ( ) , ; . * = != <> < <= > >= + - / %
    End,         // end of input
};

struct Token {
    TokenType type;
    std::string text;
    std::size_t position;  // byte offset in the input
};

// Splits SQL text into tokens. Keywords and identifiers are
// case-insensitive. `--` starts a comment that runs to the end of the line.
// Always ends with an End token. Throws ParseError.
std::vector<Token> tokenize(const std::string& input);

// "keyword SELECT", "identifier users", "'text'", ...: for error messages.
std::string describe(const Token& token);
