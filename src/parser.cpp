#include "parser.h"

#include <charconv>
#include <cstdint>

// A recursive-descent parser: one function per grammar rule, each calling
// the rules below it. The grammar:
//
//   script      := [statement] (';' [statement])* END
//   statement   := create | insert | select | delete
//   create      := CREATE TABLE ident '(' ident type (',' ident type)* ')'
//   insert      := INSERT INTO ident ['(' ident (',' ident)* ')']
//                  VALUES row (',' row)*
//   row         := '(' expr (',' expr)* ')'
//   select      := SELECT ('*' | expr (',' expr)*) FROM ident [WHERE expr]
//   delete      := DELETE FROM ident [WHERE expr]
//
// Expressions, lowest precedence first. Each level handles one group of
// operators and calls the next level for its operands, which is what makes
// "1 + 2 * 3" parse as 1 + (2 * 3):
//
//   expr        := or
//   or          := and (OR and)*
//   and         := not (AND not)*
//   not         := NOT not | comparison
//   comparison  := additive [('=' | '!=' | '<' | '<=' | '>' | '>=') additive]
//   additive    := mult (('+' | '-') mult)*
//   mult        := unary (('*' | '/' | '%') unary)*
//   unary       := '-' unary | primary
//   primary     := INTEGER | STRING | TRUE | FALSE | ident | '(' expr ')'

namespace {

class Parser {
public:
    explicit Parser(const std::string& input) : tokens_(tokenize(input)) {}

    std::vector<Statement> parse_script() {
        std::vector<Statement> statements;
        while (true) {
            if (peek().type == TokenType::End) break;
            if (accept_symbol(";")) continue;  // empty statement
            statements.push_back(parse_statement());
            if (peek().type == TokenType::End) break;
            expect_symbol(";");
        }
        return statements;
    }

    ExprPtr parse_single_expression() {
        ExprPtr expr = parse_expr();
        expect_end();
        return expr;
    }

private:
    // ---- Token helpers ----

    const Token& peek() const { return tokens_[pos_]; }
    const Token& advance() { return tokens_[pos_++]; }

    bool is_keyword(const char* kw) const {
        return peek().type == TokenType::Keyword && peek().text == kw;
    }
    bool is_symbol(const char* sym) const {
        return peek().type == TokenType::Symbol && peek().text == sym;
    }

    bool accept_keyword(const char* kw) {
        if (!is_keyword(kw)) return false;
        ++pos_;
        return true;
    }
    bool accept_symbol(const char* sym) {
        if (!is_symbol(sym)) return false;
        ++pos_;
        return true;
    }

    [[noreturn]] void error(const std::string& expected) const {
        throw ParseError("Syntax error: expected " + expected + ", found " + describe(peek()),
                         peek().position);
    }

    void expect_keyword(const char* kw) {
        if (!accept_keyword(kw)) error(kw);
    }
    void expect_symbol(const char* sym) {
        if (!accept_symbol(sym)) error(std::string("'") + sym + "'");
    }
    void expect_end() {
        if (peek().type != TokenType::End) error("end of input");
    }

    std::string expect_identifier(const char* what) {
        if (peek().type != TokenType::Identifier) error(what);
        return advance().text;
    }

    // ---- Statements ----

    Statement parse_statement() {
        if (is_keyword("CREATE")) return parse_create();
        if (is_keyword("INSERT")) return parse_insert();
        if (is_keyword("SELECT")) return parse_select();
        if (is_keyword("DELETE")) return parse_delete();
        error("CREATE, INSERT, SELECT or DELETE");
    }

    Statement parse_create() {
        expect_keyword("CREATE");
        expect_keyword("TABLE");
        CreateTableStmt stmt;
        stmt.table = expect_identifier("table name");
        expect_symbol("(");
        do {
            Column column;
            column.name = expect_identifier("column name");
            const Token& type_token = peek();
            std::string type_name = expect_identifier("column type");
            auto type = parse_type(type_name);
            if (!type) {
                throw ParseError("Unknown type '" + type_name + "' (use INT, TEXT or BOOL)",
                                 type_token.position);
            }
            column.type = *type;
            stmt.schema.columns.push_back(std::move(column));
        } while (accept_symbol(","));
        expect_symbol(")");
        return stmt;
    }

    Statement parse_insert() {
        expect_keyword("INSERT");
        expect_keyword("INTO");
        InsertStmt stmt;
        stmt.table = expect_identifier("table name");

        if (accept_symbol("(")) {
            do {
                stmt.columns.push_back(expect_identifier("column name"));
            } while (accept_symbol(","));
            expect_symbol(")");
        }

        expect_keyword("VALUES");
        do {
            expect_symbol("(");
            std::vector<ExprPtr> row;
            do {
                row.push_back(parse_expr());
            } while (accept_symbol(","));
            expect_symbol(")");
            stmt.rows.push_back(std::move(row));
        } while (accept_symbol(","));
        return stmt;
    }

    Statement parse_select() {
        expect_keyword("SELECT");
        SelectStmt stmt;
        if (!accept_symbol("*")) {
            do {
                stmt.items.push_back(parse_expr());
            } while (accept_symbol(","));
        }
        expect_keyword("FROM");
        stmt.table = expect_identifier("table name");
        if (accept_keyword("WHERE")) {
            stmt.where = parse_expr();
        }
        return stmt;
    }

    Statement parse_delete() {
        expect_keyword("DELETE");
        expect_keyword("FROM");
        DeleteStmt stmt;
        stmt.table = expect_identifier("table name");
        if (accept_keyword("WHERE")) {
            stmt.where = parse_expr();
        }
        return stmt;
    }

    // ---- Expressions ----

    static ExprPtr make_binary(BinaryOp op, ExprPtr left, ExprPtr right) {
        return std::make_unique<Expr>(Expr{BinaryExpr{op, std::move(left), std::move(right)}});
    }

    static ExprPtr make_unary(UnaryOp op, ExprPtr operand) {
        return std::make_unique<Expr>(Expr{UnaryExpr{op, std::move(operand)}});
    }

    static ExprPtr make_literal(Value value) {
        return std::make_unique<Expr>(Expr{LiteralExpr{std::move(value)}});
    }

    ExprPtr parse_expr() { return parse_or(); }

    // The loops make these operators left-associative:
    // a OR b OR c  ->  ((a OR b) OR c)
    ExprPtr parse_or() {
        ExprPtr left = parse_and();
        while (accept_keyword("OR")) {
            left = make_binary(BinaryOp::Or, std::move(left), parse_and());
        }
        return left;
    }

    ExprPtr parse_and() {
        ExprPtr left = parse_not();
        while (accept_keyword("AND")) {
            left = make_binary(BinaryOp::And, std::move(left), parse_not());
        }
        return left;
    }

    ExprPtr parse_not() {
        if (accept_keyword("NOT")) {
            return make_unary(UnaryOp::Not, parse_not());
        }
        return parse_comparison();
    }

    // No loop: "a < b < c" is a syntax error rather than something confusing.
    ExprPtr parse_comparison() {
        ExprPtr left = parse_additive();
        static const std::pair<const char*, BinaryOp> ops[] = {
            {"=", BinaryOp::Eq},    {"!=", BinaryOp::NotEq},    {"<", BinaryOp::Less},
            {"<=", BinaryOp::LessEq}, {">", BinaryOp::Greater}, {">=", BinaryOp::GreaterEq},
        };
        for (auto [sym, op] : ops) {
            if (accept_symbol(sym)) {
                return make_binary(op, std::move(left), parse_additive());
            }
        }
        return left;
    }

    ExprPtr parse_additive() {
        ExprPtr left = parse_mult();
        while (true) {
            if (accept_symbol("+")) {
                left = make_binary(BinaryOp::Add, std::move(left), parse_mult());
            } else if (accept_symbol("-")) {
                left = make_binary(BinaryOp::Sub, std::move(left), parse_mult());
            } else {
                return left;
            }
        }
    }

    ExprPtr parse_mult() {
        ExprPtr left = parse_unary();
        while (true) {
            if (accept_symbol("*")) {
                left = make_binary(BinaryOp::Mul, std::move(left), parse_unary());
            } else if (accept_symbol("/")) {
                left = make_binary(BinaryOp::Div, std::move(left), parse_unary());
            } else if (accept_symbol("%")) {
                left = make_binary(BinaryOp::Mod, std::move(left), parse_unary());
            } else {
                return left;
            }
        }
    }

    ExprPtr parse_unary() {
        if (accept_symbol("-")) {
            // "-123" becomes the literal -123 directly. This is the only way
            // to write INT64_MIN, since 9223372036854775808 itself overflows.
            if (peek().type == TokenType::Integer) {
                return make_literal(parse_integer(advance(), true));
            }
            return make_unary(UnaryOp::Negate, parse_unary());
        }
        return parse_primary();
    }

    ExprPtr parse_primary() {
        const Token& token = peek();
        switch (token.type) {
            case TokenType::Integer:
                advance();
                return make_literal(parse_integer(token, false));
            case TokenType::String:
                advance();
                return make_literal(token.text);
            case TokenType::Identifier:
                advance();
                return std::make_unique<Expr>(Expr{ColumnRefExpr{token.text}});
            case TokenType::Keyword:
                if (accept_keyword("TRUE")) return make_literal(true);
                if (accept_keyword("FALSE")) return make_literal(false);
                break;
            case TokenType::Symbol:
                if (accept_symbol("(")) {
                    ExprPtr inner = parse_expr();
                    expect_symbol(")");
                    return inner;
                }
                break;
            case TokenType::End:
                break;
        }
        error("an expression");
    }

    static Value parse_integer(const Token& token, bool negative) {
        std::string digits = negative ? "-" + token.text : token.text;
        int64_t value = 0;
        auto [ptr, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), value);
        if (ec != std::errc() || ptr != digits.data() + digits.size()) {
            throw ParseError("Integer out of range: " + digits, token.position);
        }
        return value;
    }

    std::vector<Token> tokens_;
    std::size_t pos_ = 0;
};

}  // namespace

std::vector<Statement> parse_sql(const std::string& input) {
    return Parser(input).parse_script();
}

ExprPtr parse_expression(const std::string& input) {
    return Parser(input).parse_single_expression();
}

// ---- AST printing ----

std::string to_string(BinaryOp op) {
    switch (op) {
        case BinaryOp::Or: return "OR";
        case BinaryOp::And: return "AND";
        case BinaryOp::Eq: return "=";
        case BinaryOp::NotEq: return "!=";
        case BinaryOp::Less: return "<";
        case BinaryOp::LessEq: return "<=";
        case BinaryOp::Greater: return ">";
        case BinaryOp::GreaterEq: return ">=";
        case BinaryOp::Add: return "+";
        case BinaryOp::Sub: return "-";
        case BinaryOp::Mul: return "*";
        case BinaryOp::Div: return "/";
        case BinaryOp::Mod: return "%";
    }
    return "?";
}

namespace {
struct ExprPrinter {
    std::string operator()(const LiteralExpr& e) const {
        if (type_of(e.value) == ColumnType::Text) {
            return "'" + std::get<std::string>(e.value) + "'";
        }
        return value_to_string(e.value);
    }
    std::string operator()(const ColumnRefExpr& e) const { return e.name; }
    std::string operator()(const UnaryExpr& e) const {
        return std::string(e.op == UnaryOp::Not ? "(NOT " : "(-") + to_string(*e.operand) + ")";
    }
    std::string operator()(const BinaryExpr& e) const {
        return "(" + to_string(*e.left) + " " + to_string(e.op) + " " + to_string(*e.right) + ")";
    }
};
}  // namespace

std::string to_string(const Expr& expr) { return std::visit(ExprPrinter{}, expr.node); }
