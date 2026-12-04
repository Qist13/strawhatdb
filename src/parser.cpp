#include "parser.h"

#include <charconv>
#include <cstdint>

// A recursive-descent parser: one function per grammar rule, each calling
// the rules below it. The grammar:
//
//   script      := [statement] (';' [statement])* END
//   statement   := create | index | insert | select | update | delete
//                | EXPLAIN select
//   create      := CREATE TABLE ident '(' ident type (',' ident type)* ')'
//   index       := CREATE INDEX ident ON ident '(' ident ')'
//   insert      := INSERT INTO ident ['(' ident (',' ident)* ')']
//                  VALUES row (',' row)*
//   row         := '(' expr (',' expr)* ')'
//   select      := SELECT ('*' | item (',' item)*)
//                  FROM table_ref (join)*
//                  [WHERE expr]
//                  [GROUP BY expr (',' expr)*] [HAVING expr]
//                  [ORDER BY order (',' order)*]
//                  [LIMIT INTEGER [OFFSET INTEGER]]
//   item        := expr [[AS] ident]
//   table_ref   := ident [[AS] ident]
//   join        := [INNER] JOIN table_ref ON expr  |  ',' table_ref
//   order       := expr [ASC | DESC]
//   update      := UPDATE ident SET ident '=' expr (',' ident '=' expr)*
//                  [WHERE expr]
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
//   primary     := INTEGER | STRING | TRUE | FALSE | ident ['.' ident]
//                | function '(' ('*' | expr) ')'    (only COUNT takes *)
//                | '(' expr ')'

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
        if (is_keyword("UPDATE")) return parse_update();
        if (is_keyword("DELETE")) return parse_delete();
        if (accept_keyword("EXPLAIN")) {
            if (!is_keyword("SELECT")) error("SELECT after EXPLAIN");
            return ExplainStmt{parse_select_stmt()};
        }
        error("CREATE, INSERT, SELECT, UPDATE, DELETE or EXPLAIN");
    }

    Statement parse_create() {
        expect_keyword("CREATE");
        if (accept_keyword("INDEX")) return parse_create_index();
        if (!accept_keyword("TABLE")) error("TABLE or INDEX");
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

    Statement parse_create_index() {
        CreateIndexStmt stmt;
        stmt.index = expect_identifier("index name");
        expect_keyword("ON");
        stmt.table = expect_identifier("table name");
        expect_symbol("(");
        stmt.column = expect_identifier("column name");
        if (is_symbol(",")) {
            throw ParseError("Only single-column indexes are supported", peek().position);
        }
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

    Statement parse_select() { return parse_select_stmt(); }

    SelectStmt parse_select_stmt() {
        expect_keyword("SELECT");
        SelectStmt stmt;
        if (!accept_symbol("*")) {
            do {
                SelectItem item;
                item.expr = parse_expr();
                item.alias = parse_optional_alias();
                stmt.items.push_back(std::move(item));
            } while (accept_symbol(","));
        }

        expect_keyword("FROM");
        stmt.from = parse_table_ref();
        while (true) {
            if (accept_symbol(",")) {
                stmt.joins.push_back(JoinClause{parse_table_ref(), nullptr});
            } else if (is_keyword("JOIN") || is_keyword("INNER")) {
                accept_keyword("INNER");
                expect_keyword("JOIN");
                JoinClause join;
                join.table = parse_table_ref();
                expect_keyword("ON");
                join.on = parse_expr();
                stmt.joins.push_back(std::move(join));
            } else {
                break;
            }
        }

        if (accept_keyword("WHERE")) {
            stmt.where = parse_expr();
        }
        if (accept_keyword("GROUP")) {
            expect_keyword("BY");
            do {
                stmt.group_by.push_back(parse_expr());
            } while (accept_symbol(","));
        }
        if (accept_keyword("HAVING")) {
            stmt.having = parse_expr();
        }
        if (accept_keyword("ORDER")) {
            expect_keyword("BY");
            do {
                OrderItem item;
                item.expr = parse_expr();
                if (accept_keyword("DESC")) {
                    item.descending = true;
                } else {
                    accept_keyword("ASC");
                }
                stmt.order_by.push_back(std::move(item));
            } while (accept_symbol(","));
        }
        if (accept_keyword("LIMIT")) {
            stmt.limit = parse_count("LIMIT");
            if (accept_keyword("OFFSET")) {
                stmt.offset = parse_count("OFFSET");
            }
        }
        return stmt;
    }

    // [AS] alias. Without AS, any identifier here is an alias; keywords
    // like FROM or WHERE aren't identifiers, so they end the item.
    std::string parse_optional_alias() {
        if (accept_keyword("AS")) return expect_identifier("alias");
        if (peek().type == TokenType::Identifier) return advance().text;
        return "";
    }

    TableRef parse_table_ref() {
        TableRef ref;
        ref.name = expect_identifier("table name");
        ref.alias = parse_optional_alias();
        if (ref.alias.empty()) ref.alias = ref.name;
        return ref;
    }

    uint64_t parse_count(const char* clause) {
        if (peek().type != TokenType::Integer) error(std::string("a number after ") + clause);
        const Token& token = advance();
        uint64_t value = 0;
        auto [ptr, ec] =
            std::from_chars(token.text.data(), token.text.data() + token.text.size(), value);
        if (ec != std::errc() || ptr != token.text.data() + token.text.size()) {
            throw ParseError(std::string(clause) + " value out of range", token.position);
        }
        return value;
    }

    Statement parse_update() {
        expect_keyword("UPDATE");
        UpdateStmt stmt;
        stmt.table = expect_identifier("table name");
        expect_keyword("SET");
        do {
            Assignment assignment;
            assignment.column = expect_identifier("column name");
            expect_symbol("=");
            assignment.value = parse_expr();
            stmt.assignments.push_back(std::move(assignment));
        } while (accept_symbol(","));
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

    // name '(' ... ')'. The only functions so far are the aggregates.
    ExprPtr parse_function_call(const Token& name) {
        static const std::pair<const char*, AggFunc> FUNCTIONS[] = {
            {"count", AggFunc::Count}, {"sum", AggFunc::Sum}, {"min", AggFunc::Min},
            {"max", AggFunc::Max},     {"avg", AggFunc::Avg},
        };
        std::optional<AggFunc> func;
        for (const auto& [fname, f] : FUNCTIONS) {
            if (name.text == fname) func = f;
        }
        if (!func) throw ParseError("Unknown function: " + name.text, name.position);

        expect_symbol("(");
        AggregateExpr call{*func, nullptr};
        if (!(*func == AggFunc::Count && accept_symbol("*"))) {
            call.arg = parse_expr();
        }
        expect_symbol(")");
        return std::make_unique<Expr>(Expr{std::move(call)});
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
            case TokenType::Identifier: {
                advance();
                if (is_symbol("(")) return parse_function_call(token);
                ColumnRefExpr ref{"", token.text};
                if (accept_symbol(".")) {  // table.column
                    ref.table = token.text;
                    ref.name = expect_identifier("column name");
                }
                return std::make_unique<Expr>(Expr{std::move(ref)});
            }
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
    std::string operator()(const ColumnRefExpr& e) const {
        return e.table.empty() ? e.name : e.table + "." + e.name;
    }
    std::string operator()(const UnaryExpr& e) const {
        return std::string(e.op == UnaryOp::Not ? "(NOT " : "(-") + to_string(*e.operand) + ")";
    }
    std::string operator()(const BinaryExpr& e) const {
        return "(" + to_string(*e.left) + " " + to_string(e.op) + " " + to_string(*e.right) + ")";
    }
    std::string operator()(const AggregateExpr& e) const {
        return to_string(e.func) + "(" + (e.arg ? to_string(*e.arg) : "*") + ")";
    }
};
}  // namespace

std::string to_string(const Expr& expr) { return std::visit(ExprPrinter{}, expr.node); }

std::string to_string(AggFunc func) {
    switch (func) {
        case AggFunc::Count: return "COUNT";
        case AggFunc::Sum: return "SUM";
        case AggFunc::Min: return "MIN";
        case AggFunc::Max: return "MAX";
        case AggFunc::Avg: return "AVG";
    }
    return "?";
}
