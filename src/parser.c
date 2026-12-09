#include "parser.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void error_at(NovaParser* parser, NovaToken* token, const char* message) {
    parser->had_error = 1;
    fprintf(stderr, "[line %d] Parse error", token->line);
    if (token->type == TOK_EOF) {
        fprintf(stderr, " at end");
    } else if (token->type != TOK_ERROR) {
        fprintf(stderr, " at '%.*s'", token->length, token->start);
    }
    fprintf(stderr, ": %s\n", message);
}

static void advance_tok(NovaParser* parser) {
    parser->previous = parser->current;
    for (;;) {
        parser->current = nova_lexer_next(parser->lexer);
        if (parser->current.type != TOK_ERROR) {
            break;
        }
        error_at(parser, &parser->current, parser->current.start);
    }
}

static int check(const NovaParser* parser, NovaTokenType type) {
    return parser->current.type == type;
}

static int match_tok(NovaParser* parser, NovaTokenType type) {
    if (!check(parser, type)) {
        return 0;
    }
    advance_tok(parser);
    return 1;
}

static void consume(NovaParser* parser, NovaTokenType type, const char* message) {
    if (parser->current.type == type) {
        advance_tok(parser);
        return;
    }
    error_at(parser, &parser->current, message);
}

/* --- AST Allocation Helpers --- */

static NovaExpr* new_expr(NovaExprKind kind, int line) {
    NovaExpr* expr = (NovaExpr*)calloc(1, sizeof(NovaExpr));
    expr->kind = kind;
    expr->line = line;
    return expr;
}

static NovaExpr* new_list_expr(int line) {
    NovaExpr* expr = new_expr(EXPR_LIST, line);
    if (!expr) {
        return NULL;
    }
    expr->as.list_literal.items = NULL;
    expr->as.list_literal.count = 0;
    expr->as.list_literal.capacity = 0;
    return expr;
}

static void list_expr_add_item(NovaExpr* list_expr, NovaExpr* item) {
    if (!list_expr || list_expr->kind != EXPR_LIST || !item) {
        return;
    }
    if (list_expr->as.list_literal.count >= list_expr->as.list_literal.capacity) {
        int next_cap = list_expr->as.list_literal.capacity == 0
                           ? 4
                           : list_expr->as.list_literal.capacity * 2;
        NovaExpr** next_items = (NovaExpr**)realloc(
            list_expr->as.list_literal.items, sizeof(NovaExpr*) * (size_t)next_cap);
        if (!next_items) {
            return;
        }
        list_expr->as.list_literal.items = next_items;
        list_expr->as.list_literal.capacity = next_cap;
    }
    list_expr->as.list_literal.items[list_expr->as.list_literal.count++] = item;
}

static NovaStmt* new_stmt(NovaStmtKind kind, int line) {
    NovaStmt* stmt = (NovaStmt*)calloc(1, sizeof(NovaStmt));
    if (!stmt) {
        return NULL;
    }
    stmt->kind = kind;
    stmt->line = line;
    stmt->ref_count = 1;
    return stmt;
}

static void block_add_stmt(NovaStmt* block, NovaStmt* item) {
    if (!block || !item) {
        return;
    }
    if (block->as.block.count >= block->as.block.capacity) {
        int next_cap = block->as.block.capacity == 0 ? 8 : block->as.block.capacity * 2;
        block->as.block.items = (NovaStmt**)realloc(
            block->as.block.items, sizeof(NovaStmt*) * (size_t)next_cap);
        block->as.block.capacity = next_cap;
    }
    block->as.block.items[block->as.block.count++] = item;
}

static void call_add_arg(NovaExpr* call_expr, NovaExpr* arg) {
    if (!call_expr || !arg) {
        return;
    }
    if (call_expr->as.call.arg_count >= call_expr->as.call.arg_capacity) {
        int next_cap = call_expr->as.call.arg_capacity == 0 ? 4 : call_expr->as.call.arg_capacity * 2;
        call_expr->as.call.args = (NovaExpr**)realloc(
            call_expr->as.call.args, sizeof(NovaExpr*) * (size_t)next_cap);
        call_expr->as.call.arg_capacity = next_cap;
    }
    call_expr->as.call.args[call_expr->as.call.arg_count++] = arg;
}

static void program_add_stmt(NovaProgram* prog, NovaStmt* stmt) {
    if (!prog || !stmt) {
        return;
    }
    if (prog->count >= prog->capacity) {
        int next_cap = prog->capacity == 0 ? 16 : prog->capacity * 2;
        prog->statements = (NovaStmt**)realloc(
            prog->statements, sizeof(NovaStmt*) * (size_t)next_cap);
        prog->capacity = next_cap;
    }
    prog->statements[prog->count++] = stmt;
}

/* --- Expression Parsing (Precedence: lowest -> highest) --- */

static NovaExpr* parse_expr(NovaParser* parser);
static NovaExpr* parse_or(NovaParser* parser);
static NovaExpr* parse_and(NovaParser* parser);
static NovaExpr* parse_comparison(NovaParser* parser);
static NovaExpr* parse_term(NovaParser* parser);
static NovaExpr* parse_factor(NovaParser* parser);
static NovaExpr* parse_unary(NovaParser* parser);
static NovaExpr* parse_power(NovaParser* parser);
static NovaExpr* parse_call(NovaParser* parser);
static NovaExpr* parse_primary(NovaParser* parser);
static void free_expr(NovaExpr* expr);

static NovaExpr* parse_expr(NovaParser* parser) {
    return parse_or(parser);
}

static NovaExpr* parse_or(NovaParser* parser) {
    NovaExpr* expr = parse_and(parser);
    while (match_tok(parser, TOK_OR)) {
        int line = parser->previous.line;
        NovaExpr* right = parse_and(parser);
        NovaExpr* bin = new_expr(EXPR_BINARY, line);
        bin->as.binary.op = TOK_OR;
        bin->as.binary.left = expr;
        bin->as.binary.right = right;
        expr = bin;
    }
    return expr;
}

static NovaExpr* parse_and(NovaParser* parser) {
    NovaExpr* expr = parse_comparison(parser);
    while (match_tok(parser, TOK_AND)) {
        int line = parser->previous.line;
        NovaExpr* right = parse_comparison(parser);
        NovaExpr* bin = new_expr(EXPR_BINARY, line);
        bin->as.binary.op = TOK_AND;
        bin->as.binary.left = expr;
        bin->as.binary.right = right;
        expr = bin;
    }
    return expr;
}

static NovaExpr* parse_comparison(NovaParser* parser) {
    NovaExpr* expr = parse_term(parser);
    while (check(parser, TOK_EQ) || check(parser, TOK_NEQ) ||
           check(parser, TOK_LT) || check(parser, TOK_LTE) ||
           check(parser, TOK_GT) || check(parser, TOK_GTE) ||
           check(parser, TOK_IN)) {
        NovaTokenType op = parser->current.type;
        int line = parser->current.line;
        advance_tok(parser);
        NovaExpr* right = parse_term(parser);
        NovaExpr* bin = new_expr(EXPR_BINARY, line);
        bin->as.binary.op = op;
        bin->as.binary.left = expr;
        bin->as.binary.right = right;
        expr = bin;
    }
    return expr;
}

static NovaExpr* parse_term(NovaParser* parser) {
    NovaExpr* expr = parse_factor(parser);
    while (check(parser, TOK_PLUS) || check(parser, TOK_MINUS)) {
        NovaTokenType op = parser->current.type;
        int line = parser->current.line;
        advance_tok(parser);
        NovaExpr* right = parse_factor(parser);
        NovaExpr* bin = new_expr(EXPR_BINARY, line);
        bin->as.binary.op = op;
        bin->as.binary.left = expr;
        bin->as.binary.right = right;
        expr = bin;
    }
    return expr;
}

static NovaExpr* parse_factor(NovaParser* parser) {
    NovaExpr* expr = parse_unary(parser);
    while (check(parser, TOK_STAR) || check(parser, TOK_SLASH) ||
           check(parser, TOK_DSLASH) || check(parser, TOK_PERCENT)) {
        NovaTokenType op = parser->current.type;
        int line = parser->current.line;
        advance_tok(parser);
        NovaExpr* right = parse_unary(parser);
        NovaExpr* bin = new_expr(EXPR_BINARY, line);
        bin->as.binary.op = op;
        bin->as.binary.left = expr;
        bin->as.binary.right = right;
        expr = bin;
    }
    return expr;
}

static NovaExpr* parse_unary(NovaParser* parser) {
    if (check(parser, TOK_NOT) || check(parser, TOK_MINUS) || check(parser, TOK_PLUS)) {
        NovaTokenType op = parser->current.type;
        int line = parser->current.line;
        advance_tok(parser);
        NovaExpr* right = parse_unary(parser);
        NovaExpr* u = new_expr(EXPR_UNARY, line);
        u->as.unary.op = op;
        u->as.unary.right = right;
        return u;
    }
    return parse_power(parser);
}

/* ^ is right-associative in NOVA */
static NovaExpr* parse_power(NovaParser* parser) {
    NovaExpr* expr = parse_call(parser);
    if (match_tok(parser, TOK_CARET)) {
        int line = parser->previous.line;
        NovaExpr* right = parse_power(parser);
        NovaExpr* bin = new_expr(EXPR_BINARY, line);
        bin->as.binary.op = TOK_CARET;
        bin->as.binary.left = expr;
        bin->as.binary.right = right;
        expr = bin;
    }
    return expr;
}

static NovaExpr* parse_call(NovaParser* parser) {
    NovaExpr* expr = parse_primary(parser);
    for (;;) {
        if (match_tok(parser, TOK_LPAREN)) {
            int line = parser->previous.line;
            NovaExpr* call = new_expr(EXPR_CALL, line);
            call->as.call.callee = expr;
            if (!check(parser, TOK_RPAREN)) {
                do {
                    NovaExpr* arg = parse_expr(parser);
                    call_add_arg(call, arg);
                } while (match_tok(parser, TOK_COMMA));
            }
            consume(parser, TOK_RPAREN, "Expected ')' after arguments");
            expr = call;
        } else if (match_tok(parser, TOK_LBRACKET)) {
            int line = parser->previous.line;
            NovaExpr* idx_expr = parse_expr(parser);
            consume(parser, TOK_RBRACKET, "Expected ']' after index");
            NovaExpr* index_node = new_expr(EXPR_INDEX, line);
            index_node->as.index.target = expr;
            index_node->as.index.index = idx_expr;
            expr = index_node;
        } else {
            break;
        }
    }
    return expr;
}

static NovaExpr* parse_primary(NovaParser* parser) {
    NovaToken tok = parser->current;

    if (match_tok(parser, TOK_NUMBER)) {
        NovaExpr* expr = new_expr(EXPR_LITERAL_NUMBER, tok.line);
        expr->as.number_val = strtod(tok.start, NULL);
        return expr;
    }

    if (match_tok(parser, TOK_STRING)) {
        NovaExpr* expr = new_expr(EXPR_LITERAL_STRING, tok.line);
        expr->as.string_val.start = tok.start + 1;
        expr->as.string_val.length = tok.length >= 2 ? tok.length - 2 : 0;
        return expr;
    }

    if (match_tok(parser, TOK_TRUE)) {
        NovaExpr* expr = new_expr(EXPR_LITERAL_BOOL, tok.line);
        expr->as.bool_val = 1;
        return expr;
    }

    if (match_tok(parser, TOK_FALSE)) {
        NovaExpr* expr = new_expr(EXPR_LITERAL_BOOL, tok.line);
        expr->as.bool_val = 0;
        return expr;
    }

    if (match_tok(parser, TOK_NONE)) {
        return new_expr(EXPR_LITERAL_NONE, tok.line);
    }

    if (match_tok(parser, TOK_IDENT)) {
        NovaExpr* expr = new_expr(EXPR_VAR, tok.line);
        expr->as.ident.start = tok.start;
        expr->as.ident.length = tok.length;
        return expr;
    }

    if (match_tok(parser, TOK_LBRACKET)) {
        int line = parser->previous.line;
        NovaExpr* list_expr = new_list_expr(line);
        if (!list_expr) {
            return NULL;
        }
        if (!check(parser, TOK_RBRACKET)) {
            do {
                if (check(parser, TOK_RBRACKET)) {
                    break;
                }
                NovaExpr* elem = parse_expr(parser);
                if (!elem || parser->had_error) {
                    free_expr(elem);
                    free_expr(list_expr);
                    return NULL;
                }
                list_expr_add_item(list_expr, elem);
            } while (match_tok(parser, TOK_COMMA));
        }
        consume(parser, TOK_RBRACKET, "Expected ']' after list elements");
        if (parser->had_error) {
            free_expr(list_expr);
            return NULL;
        }
        return list_expr;
    }

    if (match_tok(parser, TOK_LPAREN)) {
        NovaExpr* expr = parse_expr(parser);
        consume(parser, TOK_RPAREN, "Expected ')' after expression");
        return expr;
    }

    error_at(parser, &tok, "Expected expression");
    advance_tok(parser);
    return new_expr(EXPR_LITERAL_NONE, tok.line);
}

/* --- Statement & Indented Block Parsing --- */

static NovaStmt* parse_statement(NovaParser* parser);

static NovaStmt* parse_indented_block(NovaParser* parser) {
    int line = parser->current.line;
    NovaStmt* block = new_stmt(STMT_BLOCK, line);

    consume(parser, TOK_NEWLINE, "Expected newline before indented block");
    while (match_tok(parser, TOK_NEWLINE)) {
    }
    consume(parser, TOK_INDENT, "Expected indented block");

    while (!check(parser, TOK_DEDENT) && !check(parser, TOK_EOF)) {
        if (match_tok(parser, TOK_NEWLINE)) {
            continue;
        }
        NovaStmt* stmt = parse_statement(parser);
        block_add_stmt(block, stmt);
    }

    consume(parser, TOK_DEDENT, "Expected dedent at end of block");
    return block;
}

static NovaStmt* parse_if_stmt(NovaParser* parser) {
    int line = parser->previous.line;
    NovaStmt* stmt = new_stmt(STMT_IF, line);
    stmt->as.if_stmt.condition = parse_expr(parser);
    consume(parser, TOK_COLON, "Expected ':' after if/elif condition");
    stmt->as.if_stmt.then_branch = parse_indented_block(parser);

    if (match_tok(parser, TOK_ELIF)) {
        stmt->as.if_stmt.else_branch = parse_if_stmt(parser);
    } else if (match_tok(parser, TOK_ELSE)) {
        consume(parser, TOK_COLON, "Expected ':' after else");
        stmt->as.if_stmt.else_branch = parse_indented_block(parser);
    }

    return stmt;
}

static NovaStmt* parse_while_stmt(NovaParser* parser) {
    int line = parser->previous.line;
    NovaStmt* stmt = new_stmt(STMT_WHILE, line);
    stmt->as.while_stmt.condition = parse_expr(parser);
    consume(parser, TOK_COLON, "Expected ':' after while condition");
    stmt->as.while_stmt.body = parse_indented_block(parser);
    return stmt;
}

static NovaStmt* parse_make_func(NovaParser* parser) {
    int line = parser->previous.line;
    consume(parser, TOK_IDENT, "Expected function name after 'make'");
    NovaToken name_tok = parser->previous;

    NovaStmt* stmt = new_stmt(STMT_FUNC_DEF, line);
    stmt->as.func_def.name_start = name_tok.start;
    stmt->as.func_def.name_length = name_tok.length;

    consume(parser, TOK_LPAREN, "Expected '(' after function name");
    if (!check(parser, TOK_RPAREN)) {
        do {
            consume(parser, TOK_IDENT, "Expected parameter name");
            NovaToken param = parser->previous;
            int idx = stmt->as.func_def.param_count;
            stmt->as.func_def.params = (const char**)realloc(
                stmt->as.func_def.params, sizeof(const char*) * (size_t)(idx + 1));
            stmt->as.func_def.param_lengths = (int*)realloc(
                stmt->as.func_def.param_lengths, sizeof(int) * (size_t)(idx + 1));
            stmt->as.func_def.params[idx] = param.start;
            stmt->as.func_def.param_lengths[idx] = param.length;
            stmt->as.func_def.param_count++;
        } while (match_tok(parser, TOK_COMMA));
    }
    consume(parser, TOK_RPAREN, "Expected ')' after parameters");
    consume(parser, TOK_COLON, "Expected ':' after function header");
    stmt->as.func_def.body = parse_indented_block(parser);
    return stmt;
}

static NovaStmt* parse_return_stmt(NovaParser* parser) {
    int line = parser->previous.line;
    NovaStmt* stmt = new_stmt(STMT_RETURN, line);
    if (!check(parser, TOK_NEWLINE) && !check(parser, TOK_EOF) && !check(parser, TOK_DEDENT)) {
        stmt->as.return_value = parse_expr(parser);
    }
    if (check(parser, TOK_NEWLINE)) {
        advance_tok(parser);
    }
    return stmt;
}

static NovaStmt* parse_break_stmt(NovaParser* parser) {
    int line = parser->previous.line;
    NovaStmt* stmt = new_stmt(STMT_BREAK, line);
    if (check(parser, TOK_NEWLINE)) {
        advance_tok(parser);
    }
    return stmt;
}

static NovaStmt* parse_continue_stmt(NovaParser* parser) {
    int line = parser->previous.line;
    NovaStmt* stmt = new_stmt(STMT_CONTINUE, line);
    if (check(parser, TOK_NEWLINE)) {
        advance_tok(parser);
    }
    return stmt;
}

static NovaStmt* parse_pass_stmt(NovaParser* parser) {
    int line = parser->previous.line;
    NovaStmt* stmt = new_stmt(STMT_PASS, line);
    if (check(parser, TOK_NEWLINE)) {
        advance_tok(parser);
    }
    return stmt;
}

static NovaStmt* parse_simple_or_assign(NovaParser* parser) {
    int line = parser->current.line;
    NovaExpr* expr = parse_expr(parser);

    if (expr->kind == EXPR_VAR &&
        (check(parser, TOK_ASSIGN) || check(parser, TOK_PLUS_EQ) || check(parser, TOK_MINUS_EQ))) {
        NovaTokenType op = parser->current.type;
        advance_tok(parser);
        NovaExpr* value = parse_expr(parser);
        NovaStmt* assign = new_stmt(STMT_ASSIGN, line);
        assign->as.assign.name_start = expr->as.ident.start;
        assign->as.assign.name_length = expr->as.ident.length;
        assign->as.assign.op = op;
        assign->as.assign.value = value;
        free(expr);
        if (check(parser, TOK_NEWLINE)) {
            advance_tok(parser);
        }
        return assign;
    }

    if (expr->kind == EXPR_INDEX &&
        (check(parser, TOK_ASSIGN) || check(parser, TOK_PLUS_EQ) || check(parser, TOK_MINUS_EQ))) {
        NovaTokenType op = parser->current.type;
        advance_tok(parser);
        NovaExpr* value = parse_expr(parser);
        NovaStmt* assign = new_stmt(STMT_INDEX_ASSIGN, line);
        assign->as.index_assign.target = expr->as.index.target;
        assign->as.index_assign.index = expr->as.index.index;
        assign->as.index_assign.op = op;
        assign->as.index_assign.value = value;
        free(expr);
        if (check(parser, TOK_NEWLINE)) {
            advance_tok(parser);
        }
        return assign;
    }

    NovaStmt* stmt = new_stmt(STMT_EXPR, line);
    stmt->as.expr = expr;
    if (check(parser, TOK_NEWLINE)) {
        advance_tok(parser);
    }
    return stmt;
}

static NovaStmt* parse_statement(NovaParser* parser) {
    if (match_tok(parser, TOK_MAKE)) {
        return parse_make_func(parser);
    }
    if (match_tok(parser, TOK_IF)) {
        return parse_if_stmt(parser);
    }
    if (match_tok(parser, TOK_WHILE)) {
        return parse_while_stmt(parser);
    }
    if (match_tok(parser, TOK_RETURN)) {
        return parse_return_stmt(parser);
    }
    if (match_tok(parser, TOK_BREAK)) {
        return parse_break_stmt(parser);
    }
    if (match_tok(parser, TOK_CONTINUE)) {
        return parse_continue_stmt(parser);
    }
    if (match_tok(parser, TOK_PASS)) {
        return parse_pass_stmt(parser);
    }
    return parse_simple_or_assign(parser);
}

void nova_parser_init(NovaParser* parser, NovaLexer* lexer) {
    parser->lexer = lexer;
    parser->had_error = 0;
    advance_tok(parser);
}

NovaProgram nova_parse_program(NovaParser* parser) {
    NovaProgram program;
    program.statements = NULL;
    program.count = 0;
    program.capacity = 0;

    while (!check(parser, TOK_EOF)) {
        if (match_tok(parser, TOK_NEWLINE)) {
            continue;
        }
        if (match_tok(parser, TOK_DEDENT)) {
            error_at(parser, &parser->previous, "Unexpected dedent");
            continue;
        }
        NovaStmt* stmt = parse_statement(parser);
        program_add_stmt(&program, stmt);
    }

    return program;
}

/* --- AST Debug Printer & Cleanup --- */

static void print_indent(int n) {
    for (int i = 0; i < n; i++) {
        putchar(' ');
    }
}

static void print_expr(const NovaExpr* expr) {
    if (!expr) {
        printf("<null>");
        return;
    }
    switch (expr->kind) {
        case EXPR_LITERAL_NUMBER:
            printf("%g", expr->as.number_val);
            break;
        case EXPR_LITERAL_STRING:
            printf("\"%.*s\"", expr->as.string_val.length, expr->as.string_val.start);
            break;
        case EXPR_LITERAL_BOOL:
            printf("%s", expr->as.bool_val ? "True" : "False");
            break;
        case EXPR_LITERAL_NONE:
            printf("None");
            break;
        case EXPR_VAR:
            printf("%.*s", expr->as.ident.length, expr->as.ident.start);
            break;
        case EXPR_LIST:
            printf("[");
            for (int i = 0; i < expr->as.list_literal.count; i++) {
                if (i > 0) printf(", ");
                print_expr(expr->as.list_literal.items[i]);
            }
            printf("]");
            break;
        case EXPR_INDEX:
            print_expr(expr->as.index.target);
            printf("[");
            print_expr(expr->as.index.index);
            printf("]");
            break;
        case EXPR_UNARY:
            printf("(");
            if (expr->as.unary.op == TOK_NOT) printf("not ");
            else if (expr->as.unary.op == TOK_MINUS) printf("-");
            else printf("+");
            print_expr(expr->as.unary.right);
            printf(")");
            break;
        case EXPR_BINARY:
            printf("(");
            print_expr(expr->as.binary.left);
            printf(" op:%d ", (int)expr->as.binary.op);
            print_expr(expr->as.binary.right);
            printf(")");
            break;
        case EXPR_CALL:
            print_expr(expr->as.call.callee);
            printf("(");
            for (int i = 0; i < expr->as.call.arg_count; i++) {
                if (i > 0) printf(", ");
                print_expr(expr->as.call.args[i]);
            }
            printf(")");
            break;
    }
}

static void print_stmt(const NovaStmt* stmt, int indent) {
    if (!stmt) return;
    print_indent(indent);
    switch (stmt->kind) {
        case STMT_EXPR:
            print_expr(stmt->as.expr);
            printf("\n");
            break;
        case STMT_ASSIGN:
            printf("%.*s = ", stmt->as.assign.name_length, stmt->as.assign.name_start);
            print_expr(stmt->as.assign.value);
            printf("\n");
            break;
        case STMT_INDEX_ASSIGN: {
            const char* op_str = "=";
            if (stmt->as.index_assign.op == TOK_PLUS_EQ) op_str = "+=";
            else if (stmt->as.index_assign.op == TOK_MINUS_EQ) op_str = "-=";
            print_expr(stmt->as.index_assign.target);
            printf("[");
            print_expr(stmt->as.index_assign.index);
            printf("] %s ", op_str);
            print_expr(stmt->as.index_assign.value);
            printf("\n");
            break;
        }
        case STMT_RETURN:
            printf("return ");
            if (stmt->as.return_value) print_expr(stmt->as.return_value);
            printf("\n");
            break;
        case STMT_BREAK:
            printf("break\n");
            break;
        case STMT_CONTINUE:
            printf("continue\n");
            break;
        case STMT_PASS:
            printf("pass\n");
            break;
        case STMT_IF:
            printf("if ");
            print_expr(stmt->as.if_stmt.condition);
            printf(":\n");
            print_stmt(stmt->as.if_stmt.then_branch, indent + 2);
            if (stmt->as.if_stmt.else_branch) {
                if (stmt->as.if_stmt.else_branch->kind == STMT_IF) {
                    print_indent(indent);
                    printf("el");
                    print_stmt(stmt->as.if_stmt.else_branch, 0);
                } else {
                    print_indent(indent);
                    printf("else:\n");
                    print_stmt(stmt->as.if_stmt.else_branch, indent + 2);
                }
            }
            break;
        case STMT_WHILE:
            printf("while ");
            print_expr(stmt->as.while_stmt.condition);
            printf(":\n");
            print_stmt(stmt->as.while_stmt.body, indent + 2);
            break;
        case STMT_FUNC_DEF:
            printf("make %.*s(", stmt->as.func_def.name_length, stmt->as.func_def.name_start);
            for (int i = 0; i < stmt->as.func_def.param_count; i++) {
                if (i > 0) printf(", ");
                printf("%.*s", stmt->as.func_def.param_lengths[i], stmt->as.func_def.params[i]);
            }
            printf("):\n");
            print_stmt(stmt->as.func_def.body, indent + 2);
            break;
        case STMT_BLOCK:
            for (int i = 0; i < stmt->as.block.count; i++) {
                print_stmt(stmt->as.block.items[i], indent);
            }
            break;
    }
}

void nova_print_program(const NovaProgram* program, int indent) {
    if (!program) return;
    for (int i = 0; i < program->count; i++) {
        print_stmt(program->statements[i], indent);
    }
}

static void free_expr(NovaExpr* expr) {
    if (!expr) return;
    switch (expr->kind) {
        case EXPR_LIST:
            for (int i = 0; i < expr->as.list_literal.count; i++) {
                free_expr(expr->as.list_literal.items[i]);
            }
            free(expr->as.list_literal.items);
            break;
        case EXPR_INDEX:
            free_expr(expr->as.index.target);
            free_expr(expr->as.index.index);
            break;
        case EXPR_UNARY:
            free_expr(expr->as.unary.right);
            break;
        case EXPR_BINARY:
            free_expr(expr->as.binary.left);
            free_expr(expr->as.binary.right);
            break;
        case EXPR_CALL:
            free_expr(expr->as.call.callee);
            for (int i = 0; i < expr->as.call.arg_count; i++) {
                free_expr(expr->as.call.args[i]);
            }
            free(expr->as.call.args);
            break;
        default:
            break;
    }
    free(expr);
}

void nova_free_stmt(NovaStmt* stmt) {
    if (!stmt) return;
    stmt->ref_count--;
    if (stmt->ref_count > 0) {
        return;
    }
    switch (stmt->kind) {
        case STMT_EXPR:
            free_expr(stmt->as.expr);
            break;
        case STMT_ASSIGN:
            free_expr(stmt->as.assign.value);
            break;
        case STMT_INDEX_ASSIGN:
            free_expr(stmt->as.index_assign.target);
            free_expr(stmt->as.index_assign.index);
            free_expr(stmt->as.index_assign.value);
            break;
        case STMT_RETURN:
            free_expr(stmt->as.return_value);
            break;
        case STMT_IF:
            free_expr(stmt->as.if_stmt.condition);
            nova_free_stmt(stmt->as.if_stmt.then_branch);
            nova_free_stmt(stmt->as.if_stmt.else_branch);
            break;
        case STMT_WHILE:
            free_expr(stmt->as.while_stmt.condition);
            nova_free_stmt(stmt->as.while_stmt.body);
            break;
        case STMT_FUNC_DEF:
            free(stmt->as.func_def.params);
            free(stmt->as.func_def.param_lengths);
            nova_free_stmt(stmt->as.func_def.body);
            break;
        case STMT_BLOCK:
            for (int i = 0; i < stmt->as.block.count; i++) {
                nova_free_stmt(stmt->as.block.items[i]);
            }
            free(stmt->as.block.items);
            break;
        case STMT_BREAK:
        case STMT_CONTINUE:
        case STMT_PASS:
            break;
    }
    free(stmt);
}

void nova_free_program(NovaProgram* program) {
    if (!program) return;
    for (int i = 0; i < program->count; i++) {
        nova_free_stmt(program->statements[i]);
    }
    free(program->statements);
    program->statements = NULL;
    program->count = 0;
    program->capacity = 0;
}