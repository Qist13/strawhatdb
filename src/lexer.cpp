#include "lexer.h"

#include <algorithm>
#include <iterator>
#include <cctype>
#include <string_view>

namespace {

// Reserved words: these can't be used as table or column names.
// (Type names like INT/TEXT aren't reserved; the parser reads them as
// identifiers where a type is expected.)
constexpr std::string_view KEYWORDS[] = {
    "AND",    "AS",    "ASC",    "BY",     "CREATE", "DELETE", "DESC",
    "EXPLAIN", "FALSE", "FROM",  "GROUP",  "HAVING", "INDEX",  "INNER",  "INSERT",
    "INTO",   "JOIN",
    "LIMIT",  "NOT",   "OFFSET", "ON",     "OR",     "ORDER",  "SELECT",
    "SET",    "TABLE", "TRUE",   "UPDATE", "VALUES", "WHERE",
};

bool is_keyword(const std::string& upper) {
    return std::find(std::begin(KEYWORDS), std::end(KEYWORDS), upper) != std::end(KEYWORDS);
}

bool is_ident_start(char c) { return std::isalpha(static_cast<unsigned char>(c)) || c == '_'; }
bool is_ident_char(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }
bool is_digit(char c) { return std::isdigit(static_cast<unsigned char>(c)); }

std::string to_upper(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string to_lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

}  // namespace

std::vector<Token> tokenize(const std::string& input) {
    std::vector<Token> tokens;
    std::size_t i = 0;
    const std::size_t n = input.size();

    while (i < n) {
        char c = input[i];

        if (std::isspace(static_cast<unsigned char>(c))) {
            ++i;
            continue;
        }

        // -- comment to end of line
        if (c == '-' && i + 1 < n && input[i + 1] == '-') {
            while (i < n && input[i] != '\n') ++i;
            continue;
        }

        std::size_t start = i;

        // Keyword or identifier
        if (is_ident_start(c)) {
            while (i < n && is_ident_char(input[i])) ++i;
            std::string word = input.substr(start, i - start);
            std::string upper = to_upper(word);
            if (is_keyword(upper)) {
                tokens.push_back({TokenType::Keyword, upper, start});
            } else {
                tokens.push_back({TokenType::Identifier, to_lower(word), start});
            }
            continue;
        }

        // Integer literal. (A leading '-' is a separate Symbol token; the
        // parser turns it into negation.)
        if (is_digit(c)) {
            while (i < n && is_digit(input[i])) ++i;
            if (i < n && is_ident_start(input[i])) {
                throw ParseError("Invalid number", start);  // e.g. 123abc
            }
            tokens.push_back({TokenType::Integer, input.substr(start, i - start), start});
            continue;
        }

        // String literal: '...' with '' as an escaped quote.
        if (c == '\'') {
            std::string value;
            ++i;
            while (true) {
                if (i >= n) {
                    throw ParseError("Unterminated string", start);
                }
                if (input[i] == '\'') {
                    if (i + 1 < n && input[i + 1] == '\'') {
                        value += '\'';
                        i += 2;
                        continue;
                    }
                    ++i;  // closing quote
                    break;
                }
                value += input[i++];
            }
            tokens.push_back({TokenType::String, value, start});
            continue;
        }

        // Two-character symbols first, so "<=" isn't read as "<" then "=".
        if (i + 1 < n) {
            std::string two = input.substr(i, 2);
            if (two == "!=" || two == "<>" || two == "<=" || two == ">=") {
                tokens.push_back({TokenType::Symbol, two == "<>" ? "!=" : two, start});
                i += 2;
                continue;
            }
        }

        if (std::string_view("(),;.*=<>+-/%").find(c) != std::string_view::npos) {
            tokens.push_back({TokenType::Symbol, std::string(1, c), start});
            ++i;
            continue;
        }

        throw ParseError(std::string("Unexpected character '") + c + "'", start);
    }

    tokens.push_back({TokenType::End, "", n});
    return tokens;
}

std::string describe(const Token& token) {
    switch (token.type) {
        case TokenType::Keyword: return "keyword " + token.text;
        case TokenType::Identifier: return "identifier " + token.text;
        case TokenType::Integer: return "number " + token.text;
        case TokenType::String: return "string '" + token.text + "'";
        case TokenType::Symbol: return "'" + token.text + "'";
        case TokenType::End: return "end of input";
    }
    return "?";
}
