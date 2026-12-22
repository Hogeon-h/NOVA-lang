#include "parser.h"
#include "nova_atomic.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char* dup_token_str(const char* src, int len) {
    if (len < 0) len = 0;
    char* out = (char*)malloc((size_t)len + 1);
    if (!out) return NULL;
    if (len > 0 && src != NULL) {
        memcpy(out, src, (size_t)len);
    }
    out[len] = '\0';
    return out;
}

static int token_is_ident_named(const NovaToken* tok, const char* name) {
    if (!tok || !name) return 0;
    size_t nlen = strlen(name);
    return tok->type == TOK_IDENT &&
           tok->length == (int)nlen &&
           tok->start != NULL &&
           strncmp(tok->start, name, nlen) == 0;
}

static int is_assign_op(NovaTokenType type) {
    switch (type) {
        case TOK_ASSIGN:
        case TOK_PLUS_EQ:
        case TOK_MINUS_EQ:
        case TOK_STAR_EQ:
        case TOK_SLASH_EQ:
        case TOK_DSLASH_EQ:
        case TOK_PERCENT_EQ:
        case TOK_CARET_EQ:
            return 1;
        default:
            return 0;
    }
}

static const char* assign_op_str(NovaTokenType op) {
    switch (op) {
        case TOK_PLUS_EQ: return "+=";
        case TOK_MINUS_EQ: return "-=";
        case TOK_STAR_EQ: return "*=";
        case TOK_SLASH_EQ: return "/=";
        case TOK_DSLASH_EQ: return "//=";
        case TOK_PERCENT_EQ: return "%=";
        case TOK_CARET_EQ: return "^=";
        case TOK_ASSIGN:
        default:
            return "=";
    }
}

static void error_at(NovaParser* parser, NovaToken* token, const char* message) {
    parser->had_error = 1;
    if (parser->panic_mode) return;
    parser->panic_mode = 1;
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

static int is_stmt_boundary_keyword(NovaParser* parser, NovaTokenType type) {
    switch (type) {
        case TOK_MAKE:
        case TOK_CLASS:
        case TOK_TRY:
        case TOK_CATCH:
        case TOK_FINALLY:
        case TOK_IF:
        case TOK_WHILE:
        case TOK_FOR:
        case TOK_RETURN:
        case TOK_BREAK:
        case TOK_CONTINUE:
        case TOK_PASS:
            return 1;
        case TOK_IDENT:
            return token_is_ident_named(&parser->current, "global");
        default:
            return 0;
    }
}

static void synchronize_stmt(NovaParser* parser) {
    int advanced = 0;
    while (!check(parser, TOK_EOF) && !check(parser, TOK_DEDENT)) {
        if (check(parser, TOK_NEWLINE)) {
            advance_tok(parser);
            return;
        }
        if ((advanced || parser->current.line > parser->previous.line) &&
            is_stmt_boundary_keyword(parser, parser->current.type)) {
            return;
        }
        advance_tok(parser);
        advanced = 1;
    }
}

/* --- AST Allocation Helpers --- */

static NovaExpr* new_expr(NovaExprKind kind, int line) {
    NovaExpr* expr = (NovaExpr*)calloc(1, sizeof(NovaExpr));
    if (!expr) return NULL;
    expr->kind = kind;
    expr->line = line;
    expr->ref_count = 1;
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

static void free_expr(NovaExpr* expr);
void nova_free_stmt(NovaStmt* stmt);

static int next_grown_capacity(int current_cap, int initial_cap) {
    if (current_cap <= 0) {
        return initial_cap;
    }
    if (current_cap > INT_MAX / 2) {
        return -1;
    }
    return current_cap * 2;
}

static void list_expr_add_item(NovaParser* parser, NovaExpr* list_expr, NovaExpr* item) {
    if (!list_expr || (list_expr->kind != EXPR_LIST && list_expr->kind != EXPR_DICT)) {
        free_expr(item);
        return;
    }
    if (!item) {
        if (parser) parser->had_error = 1;
        return;
    }
    if (list_expr->as.list_literal.count >= list_expr->as.list_literal.capacity) {
        int next_cap = next_grown_capacity(list_expr->as.list_literal.capacity, 4);
        if (next_cap < 0) {
            if (parser) parser->had_error = 1;
            free_expr(item);
            return;
        }
        NovaExpr** next_items = (NovaExpr**)realloc(
            list_expr->as.list_literal.items, sizeof(NovaExpr*) * (size_t)next_cap);
        if (!next_items) {
            if (parser) parser->had_error = 1;
            free_expr(item);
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

static int global_stmt_add_name(NovaParser* parser, NovaStmt* stmt, const char* start, int len) {
    if (!stmt || stmt->kind != STMT_GLOBAL) {
        return 0;
    }
    if (stmt->as.global_stmt.count >= stmt->as.global_stmt.capacity) {
        int next_cap = next_grown_capacity(stmt->as.global_stmt.capacity, 4);
        if (next_cap < 0) {
            if (parser) parser->had_error = 1;
            return 0;
        }
        const char** next_names = (const char**)realloc(
            stmt->as.global_stmt.names, sizeof(const char*) * (size_t)next_cap);
        int* next_lens = (int*)realloc(
            stmt->as.global_stmt.name_lengths, sizeof(int) * (size_t)next_cap);
        if (!next_names || !next_lens) {
            if (next_names) stmt->as.global_stmt.names = next_names;
            if (next_lens) stmt->as.global_stmt.name_lengths = next_lens;
            if (parser) parser->had_error = 1;
            return 0;
        }
        stmt->as.global_stmt.names = next_names;
        stmt->as.global_stmt.name_lengths = next_lens;
        stmt->as.global_stmt.capacity = next_cap;
    }

    char* copy = dup_token_str(start, len);
    if (!copy) {
        if (parser) parser->had_error = 1;
        return 0;
    }

    int idx = stmt->as.global_stmt.count;
    stmt->as.global_stmt.names[idx] = copy;
    stmt->as.global_stmt.name_lengths[idx] = len;
    stmt->as.global_stmt.count++;
    return 1;
}

static void block_add_stmt(NovaParser* parser, NovaStmt* block, NovaStmt* item) {
    if (!block || block->kind != STMT_BLOCK) {
        nova_free_stmt(item);
        return;
    }
    if (!item) {
        if (parser) parser->had_error = 1;
        return;
    }
    if (block->as.block.count >= block->as.block.capacity) {
        int next_cap = next_grown_capacity(block->as.block.capacity, 8);
        if (next_cap < 0) {
            if (parser) parser->had_error = 1;
            nova_free_stmt(item);
            return;
        }
        NovaStmt** next_items = (NovaStmt**)realloc(
            block->as.block.items, sizeof(NovaStmt*) * (size_t)next_cap);
        if (!next_items) {
            if (parser) parser->had_error = 1;
            nova_free_stmt(item);
            return;
        }
        block->as.block.items = next_items;
        block->as.block.capacity = next_cap;
    }
    block->as.block.items[block->as.block.count++] = item;
}

static void call_add_arg(NovaParser* parser, NovaExpr* call_expr, NovaExpr* arg,
                         const char* arg_name, int arg_name_len,
                         NovaArgExpansion expansion) {
    if (!call_expr || call_expr->kind != EXPR_CALL) {
        free_expr(arg);
        free((void*)arg_name);
        return;
    }
    if (!arg) {
        if (parser) parser->had_error = 1;
        free((void*)arg_name);
        return;
    }
    if (call_expr->as.call.arg_count >= call_expr->as.call.arg_capacity) {
        int next_cap = next_grown_capacity(call_expr->as.call.arg_capacity, 4);
        if (next_cap < 0) {
            if (parser) parser->had_error = 1;
            free_expr(arg);
            free((void*)arg_name);
            return;
        }
        NovaExpr** next_args = (NovaExpr**)realloc(
            call_expr->as.call.args, sizeof(NovaExpr*) * (size_t)next_cap);
        const char** next_names = (const char**)realloc(
            call_expr->as.call.arg_names, sizeof(const char*) * (size_t)next_cap);
        int* next_lens = (int*)realloc(
            call_expr->as.call.arg_name_lengths, sizeof(int) * (size_t)next_cap);
        unsigned char* next_expansions = (unsigned char*)realloc(
            call_expr->as.call.arg_expansions, sizeof(unsigned char) * (size_t)next_cap);
        if (!next_args || !next_names || !next_lens || !next_expansions) {
            if (next_args) call_expr->as.call.args = next_args;
            if (next_names) call_expr->as.call.arg_names = next_names;
            if (next_lens) call_expr->as.call.arg_name_lengths = next_lens;
            if (next_expansions) call_expr->as.call.arg_expansions = next_expansions;
            if (parser) parser->had_error = 1;
            free_expr(arg);
            free((void*)arg_name);
            return;
        }
        call_expr->as.call.args = next_args;
        call_expr->as.call.arg_names = next_names;
        call_expr->as.call.arg_name_lengths = next_lens;
        call_expr->as.call.arg_expansions = next_expansions;
        call_expr->as.call.arg_capacity = next_cap;
    }
    int idx = call_expr->as.call.arg_count;
    call_expr->as.call.args[idx] = arg;
    call_expr->as.call.arg_names[idx] = arg_name;
    call_expr->as.call.arg_name_lengths[idx] = arg_name ? arg_name_len : 0;
    call_expr->as.call.arg_expansions[idx] = (unsigned char)expansion;
    call_expr->as.call.arg_count++;
}

static void program_add_stmt(NovaParser* parser, NovaProgram* prog, NovaStmt* stmt) {
    if (!prog) {
        nova_free_stmt(stmt);
        return;
    }
    if (!stmt) {
        if (parser) parser->had_error = 1;
        return;
    }
    if (prog->count >= prog->capacity) {
        int next_cap = next_grown_capacity(prog->capacity, 16);
        if (next_cap < 0) {
            if (parser) parser->had_error = 1;
            nova_free_stmt(stmt);
            return;
        }
        NovaStmt** next_stmts = (NovaStmt**)realloc(
            prog->statements, sizeof(NovaStmt*) * (size_t)next_cap);
        if (!next_stmts) {
            if (parser) parser->had_error = 1;
            nova_free_stmt(stmt);
            return;
        }
        prog->statements = next_stmts;
        prog->capacity = next_cap;
    }
    prog->statements[prog->count++] = stmt;
}

static NovaExpr* parse_expr(NovaParser* parser);

static int append_param_to_list(NovaParser* parser, const char*** params, int** param_lens,
                                 NovaExpr*** defaults, int* param_count,
                                 NovaToken param, int* seen_default) {
    int idx = *param_count;
    if (idx >= INT_MAX) {
        parser->had_error = 1;
        return 0;
    }
    const char** next_params = (const char**)realloc(*params, sizeof(const char*) * (size_t)(idx + 1));
    if (next_params) *params = next_params;
    int* next_lens = (int*)realloc(*param_lens, sizeof(int) * (size_t)(idx + 1));
    if (next_lens) *param_lens = next_lens;
    NovaExpr** next_defaults = (NovaExpr**)realloc(*defaults, sizeof(NovaExpr*) * (size_t)(idx + 1));
    if (next_defaults) *defaults = next_defaults;

    if (!next_params || !next_lens || !next_defaults) {
        parser->had_error = 1;
        return 0;
    }

    char* param_copy = dup_token_str(param.start, param.length);
    if (!param_copy) {
        parser->had_error = 1;
        return 0;
    }

    (*params)[idx] = param_copy;
    (*param_lens)[idx] = param.length;
    (*defaults)[idx] = NULL;
    (*param_count)++;

    if (match_tok(parser, TOK_ASSIGN)) {
        *seen_default = 1;
        NovaExpr* def_expr = parse_expr(parser);
        if (!def_expr || parser->had_error) {
            free_expr(def_expr);
            return 0;
        }
        (*defaults)[idx] = def_expr;
    } else if (*seen_default) {
        error_at(parser, &param, "Non-default parameter follows default parameter");
        return 0;
    }

    return 1;
}

static int parse_param_list_tail(NovaParser* parser, NovaTokenType stop_tok,
                                 const char*** params, int** param_lens,
                                 NovaExpr*** defaults, int* param_count,
                                 const char** vararg_name, int* vararg_len,
                                 const char** kwarg_name, int* kwarg_len) {
    int seen_default = 0;
    int seen_vararg = 0;
    int seen_kwarg = 0;

    while (!check(parser, stop_tok) && !check(parser, TOK_EOF)) {
        if (match_tok(parser, TOK_STAR)) {
            NovaToken star_tok = parser->previous;
            if (seen_kwarg) {
                error_at(parser, &star_tok, "*args parameter cannot follow **kwargs");
                return 0;
            }
            if (seen_vararg) {
                error_at(parser, &star_tok, "Duplicate *args parameter");
                return 0;
            }
            consume(parser, TOK_IDENT, "Expected parameter name after '*'");
            if (parser->had_error) return 0;
            NovaToken name_tok = parser->previous;
            if (check(parser, TOK_ASSIGN)) {
                error_at(parser, &parser->current, "*args parameter cannot have a default value");
                return 0;
            }
            char* copy = dup_token_str(name_tok.start, name_tok.length);
            if (!copy) {
                parser->had_error = 1;
                return 0;
            }
            *vararg_name = copy;
            *vararg_len = name_tok.length;
            seen_vararg = 1;
        } else if (match_tok(parser, TOK_DSTAR) || match_tok(parser, TOK_CARET)) {
            NovaToken kw_tok = parser->previous;
            if (seen_kwarg) {
                error_at(parser, &kw_tok, "Duplicate **kwargs parameter");
                return 0;
            }
            consume(parser, TOK_IDENT, "Expected parameter name after '**'");
            if (parser->had_error) return 0;
            NovaToken name_tok = parser->previous;
            if (check(parser, TOK_ASSIGN)) {
                error_at(parser, &parser->current, "**kwargs parameter cannot have a default value");
                return 0;
            }
            char* copy = dup_token_str(name_tok.start, name_tok.length);
            if (!copy) {
                parser->had_error = 1;
                return 0;
            }
            *kwarg_name = copy;
            *kwarg_len = name_tok.length;
            seen_kwarg = 1;
        } else {
            if (seen_kwarg) {
                error_at(parser, &parser->current, "Parameter cannot follow **kwargs");
                return 0;
            }
            if (seen_vararg) {
                error_at(parser, &parser->current, "Positional parameter cannot follow *args");
                return 0;
            }
            consume(parser, TOK_IDENT, "Expected parameter name");
            if (parser->had_error) return 0;
            NovaToken param = parser->previous;
            if (!append_param_to_list(parser, params, param_lens, defaults,
                                      param_count, param, &seen_default)) {
                return 0;
            }
        }

        if (!match_tok(parser, TOK_COMMA)) {
            break;
        }
        if (check(parser, stop_tok)) {
            break;
        }
    }
    return 1;
}

/* --- Expression Parsing (Precedence: lowest -> highest) --- */

static NovaExpr* parse_expr(NovaParser* parser);
static NovaExpr* parse_lambda_expr(NovaParser* parser);
static NovaExpr* parse_ternary(NovaParser* parser);
static NovaExpr* parse_or(NovaParser* parser);
static NovaExpr* parse_and(NovaParser* parser);
static NovaExpr* parse_comparison(NovaParser* parser);
static NovaExpr* parse_comparison_chain(NovaParser* parser);
static NovaExpr* parse_term(NovaParser* parser);
static NovaExpr* parse_bitor(NovaParser* parser);
static NovaExpr* parse_factor(NovaParser* parser);
static NovaExpr* parse_unary(NovaParser* parser);
static NovaExpr* parse_power(NovaParser* parser);
static NovaExpr* parse_call(NovaParser* parser);
static NovaExpr* parse_primary(NovaParser* parser);
static NovaExpr* parse_tuple_rest(NovaParser* parser, NovaExpr* first);
static NovaTokenType peek_next_type(NovaParser* parser);
static NovaStmt* parse_indented_block(NovaParser* parser);

/* 식 깊이 제한: 괄호 · 단항 연산 · 이어진 이항 연산 · 호출/인덱스 하나마다 1 씩 센다.
   파서와 실행기는 식 트리를 재귀로 따라가서, 제한이 없으면 아주 깊은 식이 C 스택을 넘쳐 프로그램이 죽는다 */
#ifndef NOVA_MAX_EXPR_DEPTH
#define NOVA_MAX_EXPR_DEPTH 200
#endif

static int expr_depth_enter(NovaParser* parser) {
    if (++parser->expr_depth > NOVA_MAX_EXPR_DEPTH) {
        error_at(parser, &parser->current, "Expression is nested too deeply");
        return 0;
    }
    return 1;
}

static NovaExpr* parse_lambda_expr_body(NovaParser* parser);
static NovaExpr* parse_ternary_body(NovaParser* parser);
static NovaExpr* parse_or_body(NovaParser* parser);
static NovaExpr* parse_and_body(NovaParser* parser);
static NovaExpr* parse_term_body(NovaParser* parser);
static NovaExpr* parse_factor_body(NovaParser* parser);
static NovaExpr* parse_unary_body(NovaParser* parser);
static NovaExpr* parse_power_body(NovaParser* parser);
static NovaExpr* parse_call_body(NovaParser* parser);
static NovaExpr* parse_bin_level_body(NovaParser* parser, NovaExpr* (*next)(NovaParser*),
                                      NovaTokenType a, NovaTokenType b);

/* 각 단계는 끝날 때 깊이를 들어올 때 값으로 되돌린다 (어느 길로 돌아가든) */
#define NOVA_DEPTH_WRAP(name, enter)                                  \
    static NovaExpr* name(NovaParser* parser) {                       \
        int saved_depth = parser->expr_depth;                         \
        NovaExpr* e = NULL;                                           \
        if (!(enter) || expr_depth_enter(parser)) e = name##_body(parser); \
        parser->expr_depth = saved_depth;                             \
        return e;                                                     \
    }
NOVA_DEPTH_WRAP(parse_lambda_expr, 1)
NOVA_DEPTH_WRAP(parse_ternary, 1)
NOVA_DEPTH_WRAP(parse_or, 0)
NOVA_DEPTH_WRAP(parse_and, 0)
NOVA_DEPTH_WRAP(parse_term, 0)
NOVA_DEPTH_WRAP(parse_factor, 0)
NOVA_DEPTH_WRAP(parse_unary, 0)
NOVA_DEPTH_WRAP(parse_power, 0)
NOVA_DEPTH_WRAP(parse_call, 0)
#undef NOVA_DEPTH_WRAP

static NovaExpr* parse_bin_level(NovaParser* parser, NovaExpr* (*next)(NovaParser*),
                                 NovaTokenType a, NovaTokenType b) {
    int saved_depth = parser->expr_depth;
    NovaExpr* e = parse_bin_level_body(parser, next, a, b);
    parser->expr_depth = saved_depth;
    return e;
}

static NovaExpr* parse_expr(NovaParser* parser) {
    if (match_tok(parser, TOK_LAMBDA)) {
        return parse_lambda_expr(parser);
    }
    return parse_ternary(parser);
}

static NovaExpr* parse_lambda_expr_body(NovaParser* parser) {
    int line = parser->previous.line;
    NovaExpr* expr = new_expr(EXPR_LAMBDA, line);
    if (!expr) {
        parser->had_error = 1;
        return NULL;
    }

    if (!parse_param_list_tail(parser, TOK_COLON,
                               &expr->as.lambda_expr.params,
                               &expr->as.lambda_expr.param_lengths,
                               &expr->as.lambda_expr.default_values,
                               &expr->as.lambda_expr.param_count,
                               &expr->as.lambda_expr.vararg_name,
                               &expr->as.lambda_expr.vararg_len,
                               &expr->as.lambda_expr.kwarg_name,
                               &expr->as.lambda_expr.kwarg_len)) {
        free_expr(expr);
        return NULL;
    }

    consume(parser, TOK_COLON, "Expected ':' after lambda parameters");
    if (parser->had_error) {
        free_expr(expr);
        return NULL;
    }

    expr->as.lambda_expr.body_expr = parse_expr(parser);
    if (!expr->as.lambda_expr.body_expr || parser->had_error) {
        free_expr(expr);
        return NULL;
    }
    return expr;
}

static NovaExpr* parse_ternary_body(NovaParser* parser) {
    NovaExpr* then_expr = parse_or(parser);
    if (!then_expr || parser->had_error) {
        free_expr(then_expr);
        return NULL;
    }

    if (check(parser, TOK_IF)) {
        int line = parser->current.line;
        advance_tok(parser);

        NovaExpr* cond = parse_or(parser);
        if (!cond || parser->had_error) {
            free_expr(then_expr);
            free_expr(cond);
            return NULL;
        }

        if (!check(parser, TOK_ELSE)) {
            error_at(parser, &parser->current, "Expected 'else' in conditional expression");
            free_expr(then_expr);
            free_expr(cond);
            return NULL;
        }
        advance_tok(parser);

        NovaExpr* else_expr = parse_ternary(parser);
        if (!else_expr || parser->had_error) {
            free_expr(then_expr);
            free_expr(cond);
            free_expr(else_expr);
            return NULL;
        }

        NovaExpr* node = new_expr(EXPR_TERNARY, line);
        if (!node) {
            parser->had_error = 1;
            free_expr(then_expr);
            free_expr(cond);
            free_expr(else_expr);
            return NULL;
        }
        node->as.ternary.cond = cond;
        node->as.ternary.then_expr = then_expr;
        node->as.ternary.else_expr = else_expr;
        return node;
    }

    return then_expr;
}

static NovaExpr* parse_or_body(NovaParser* parser) {
    NovaExpr* expr = parse_and(parser);
    if (!expr) return NULL;
    while (match_tok(parser, TOK_OR)) {
        int line = parser->previous.line;
        NovaExpr* right = parse_and(parser);
        if (!right) {
            free_expr(expr);
            return NULL;
        }
        NovaExpr* bin = new_expr(EXPR_BINARY, line);
        if (!bin) {
            parser->had_error = 1;
            free_expr(expr);
            free_expr(right);
            return NULL;
        }
        bin->as.binary.op = TOK_OR;
        bin->as.binary.left = expr;
        bin->as.binary.right = right;
        expr = bin;
        if (!expr_depth_enter(parser)) {
            free_expr(expr);
            return NULL;
        }
    }
    return expr;
}

static NovaExpr* parse_and_body(NovaParser* parser) {
    NovaExpr* expr = parse_comparison(parser);
    if (!expr) return NULL;
    while (match_tok(parser, TOK_AND)) {
        int line = parser->previous.line;
        NovaExpr* right = parse_comparison(parser);
        if (!right) {
            free_expr(expr);
            return NULL;
        }
        NovaExpr* bin = new_expr(EXPR_BINARY, line);
        if (!bin) {
            parser->had_error = 1;
            free_expr(expr);
            free_expr(right);
            return NULL;
        }
        bin->as.binary.op = TOK_AND;
        bin->as.binary.left = expr;
        bin->as.binary.right = right;
        expr = bin;
        if (!expr_depth_enter(parser)) {
            free_expr(expr);
            return NULL;
        }
    }
    return expr;
}

/* a is b · a is not b. is 는 식 뒤에서만 특별하다 (이름으로 계속 쓸 수 있음) */
static NovaExpr* parse_comparison(NovaParser* parser) {
    NovaExpr* left = parse_comparison_chain(parser);
    while (left && !parser->had_error && token_is_ident_named(&parser->current, "is")) {
        int line = parser->current.line;
        advance_tok(parser);
        int negate = match_tok(parser, TOK_NOT);
        NovaExpr* right = parse_bitor(parser);
        NovaExpr* bin = right && !parser->had_error ? new_expr(EXPR_BINARY, line) : NULL;
        if (!bin) {
            parser->had_error = 1;
            free_expr(left);
            free_expr(right);
            return NULL;
        }
        bin->as.binary.op = TOK_IS;
        bin->as.binary.left = left;
        bin->as.binary.right = right;
        left = bin;
        if (negate) {
            NovaExpr* u = new_expr(EXPR_UNARY, line);
            if (!u) {
                parser->had_error = 1;
                free_expr(bin);
                return NULL;
            }
            u->as.unary.op = TOK_NOT;
            u->as.unary.right = bin;
            left = u;
        }
    }
    return left;
}

static NovaExpr* parse_comparison_chain(NovaParser* parser) {
    NovaExpr* first = parse_bitor(parser);
    if (!first) return NULL;

    NovaExpr** operands = NULL;
    NovaTokenType* ops = NULL;
    int count = 0;
    int cap = 0;

    for (;;) {
        NovaTokenType op;

        if (check(parser, TOK_EQ) || check(parser, TOK_NEQ) ||
            check(parser, TOK_LT) || check(parser, TOK_LTE) ||
            check(parser, TOK_GT) || check(parser, TOK_GTE) ||
            check(parser, TOK_IN)) {
            op = parser->current.type;
            advance_tok(parser);
        } else if (check(parser, TOK_NOT)) {
            NovaToken not_tok = parser->current;
            advance_tok(parser);
            if (check(parser, TOK_IN)) {
                advance_tok(parser);
                op = TOK_NOT;
            } else {
                error_at(parser, &not_tok, "Unexpected 'not' in comparison expression");
                for (int i = 0; i < count; i++) free_expr(operands[i]);
                free(operands);
                free(ops);
                if (count == 0) free_expr(first); /* count > 0 이면 operands[0] 이 first 라서 위에서 이미 해제됨 */
                return NULL;
            }
        } else {
            break;
        }

        NovaExpr* right = parse_bitor(parser);
        if (!right) {
            for (int i = 0; i < count; i++) free_expr(operands[i]);
            free(operands);
            free(ops);
            if (count == 0) free_expr(first); /* count > 0 이면 operands[0] 이 first 라서 위에서 이미 해제됨 */
            return NULL;
        }

        if (count == 0) {
            cap = 4;
            operands = (NovaExpr**)calloc((size_t)cap, sizeof(NovaExpr*));
            ops = (NovaTokenType*)calloc((size_t)(cap - 1), sizeof(NovaTokenType));
            if (!operands || !ops) {
                parser->had_error = 1;
                free(operands);
                free(ops);
                free_expr(right);
                free_expr(first);
                return NULL;
            }
            operands[0] = first;
            operands[1] = right;
            ops[0] = op;
            count = 2;
        } else {
            if (count >= cap) {
                int next_cap = next_grown_capacity(cap, 4);
                if (next_cap < 0) {
                    parser->had_error = 1;
                    for (int i = 0; i < count; i++) free_expr(operands[i]);
                    free(operands);
                    free(ops);
                    free_expr(right);
                    return NULL;
                }
                NovaExpr** next_ops_expr = (NovaExpr**)realloc(
                    operands, sizeof(NovaExpr*) * (size_t)next_cap);
                NovaTokenType* next_ops = (NovaTokenType*)realloc(
                    ops, sizeof(NovaTokenType) * (size_t)(next_cap - 1));
                if (!next_ops_expr || !next_ops) {
                    parser->had_error = 1;
                    if (next_ops_expr) operands = next_ops_expr;
                    if (next_ops) ops = next_ops;
                    for (int i = 0; i < count; i++) free_expr(operands[i]);
                    free(operands);
                    free(ops);
                    free_expr(right);
                    return NULL;
                }
                operands = next_ops_expr;
                ops = next_ops;
                cap = next_cap;
            }
            ops[count - 1] = op;
            operands[count] = right;
            count++;
        }
    }

    if (count == 0) {
        return first;
    }

    if (count == 2) {
        NovaExpr* left = operands[0];
        NovaExpr* right = operands[1];
        NovaTokenType op = ops[0];
        int line = left->line;
        free(operands);
        free(ops);

        if (op == TOK_NOT) {
            NovaExpr* bin = new_expr(EXPR_BINARY, line);
            if (!bin) {
                parser->had_error = 1;
                free_expr(left);
                free_expr(right);
                return NULL;
            }
            bin->as.binary.op = TOK_IN;
            bin->as.binary.left = left;
            bin->as.binary.right = right;

            NovaExpr* negated = new_expr(EXPR_UNARY, line);
            if (!negated) {
                parser->had_error = 1;
                free_expr(bin);
                return NULL;
            }
            negated->as.unary.op = TOK_NOT;
            negated->as.unary.right = bin;
            return negated;
        }

        NovaExpr* bin = new_expr(EXPR_BINARY, line);
        if (!bin) {
            parser->had_error = 1;
            free_expr(left);
            free_expr(right);
            return NULL;
        }
        bin->as.binary.op = op;
        bin->as.binary.left = left;
        bin->as.binary.right = right;
        return bin;
    }

    NovaExpr* chain = new_expr(EXPR_CHAINED_CMP, first->line);
    if (!chain) {
        parser->had_error = 1;
        for (int i = 0; i < count; i++) free_expr(operands[i]);
        free(operands);
        free(ops);
        return NULL;
    }
    chain->as.chained_cmp.operands = operands;
    chain->as.chained_cmp.ops = ops;
    chain->as.chained_cmp.count = count;
    return chain;
}

/* 비트 연산 (Python 순서: | < & < << >> < + -). ^ 는 NOVA 에서 거듭제곱이라 xor 는 xor() */
static NovaExpr* parse_bin_level_body(NovaParser* parser, NovaExpr* (*next)(NovaParser*),
                                      NovaTokenType a, NovaTokenType b) {
    NovaExpr* expr = next(parser);
    if (!expr) return NULL;
    while (check(parser, a) || (b != TOK_ERROR && check(parser, b))) {
        NovaTokenType op = parser->current.type;
        int line = parser->current.line;
        advance_tok(parser);
        NovaExpr* right = next(parser);
        if (!right) {
            free_expr(expr);
            return NULL;
        }
        NovaExpr* bin = new_expr(EXPR_BINARY, line);
        if (!bin) {
            parser->had_error = 1;
            free_expr(expr);
            free_expr(right);
            return NULL;
        }
        bin->as.binary.op = op;
        bin->as.binary.left = expr;
        bin->as.binary.right = right;
        expr = bin;
        if (!expr_depth_enter(parser)) {
            free_expr(expr);
            return NULL;
        }
    }
    return expr;
}
static NovaExpr* parse_shift(NovaParser* parser) { return parse_bin_level(parser, parse_term, TOK_SHL, TOK_SHR); }
static NovaExpr* parse_bitand(NovaParser* parser) { return parse_bin_level(parser, parse_shift, TOK_AMP, TOK_ERROR); }
static NovaExpr* parse_bitor(NovaParser* parser) { return parse_bin_level(parser, parse_bitand, TOK_PIPE, TOK_ERROR); }

static NovaExpr* parse_term_body(NovaParser* parser) {
    NovaExpr* expr = parse_factor(parser);
    if (!expr) return NULL;
    while (check(parser, TOK_PLUS) || check(parser, TOK_MINUS)) {
        NovaTokenType op = parser->current.type;
        int line = parser->current.line;
        advance_tok(parser);
        NovaExpr* right = parse_factor(parser);
        if (!right) {
            free_expr(expr);
            return NULL;
        }
        NovaExpr* bin = new_expr(EXPR_BINARY, line);
        if (!bin) {
            parser->had_error = 1;
            free_expr(expr);
            free_expr(right);
            return NULL;
        }
        bin->as.binary.op = op;
        bin->as.binary.left = expr;
        bin->as.binary.right = right;
        expr = bin;
        if (!expr_depth_enter(parser)) {
            free_expr(expr);
            return NULL;
        }
    }
    return expr;
}

static NovaExpr* parse_factor_body(NovaParser* parser) {
    NovaExpr* expr = parse_unary(parser);
    if (!expr) return NULL;
    while (check(parser, TOK_STAR) || check(parser, TOK_SLASH) ||
           check(parser, TOK_DSLASH) || check(parser, TOK_PERCENT)) {
        NovaTokenType op = parser->current.type;
        int line = parser->current.line;
        advance_tok(parser);
        NovaExpr* right = parse_unary(parser);
        if (!right) {
            free_expr(expr);
            return NULL;
        }
        NovaExpr* bin = new_expr(EXPR_BINARY, line);
        if (!bin) {
            parser->had_error = 1;
            free_expr(expr);
            free_expr(right);
            return NULL;
        }
        bin->as.binary.op = op;
        bin->as.binary.left = expr;
        bin->as.binary.right = right;
        expr = bin;
        if (!expr_depth_enter(parser)) {
            free_expr(expr);
            return NULL;
        }
    }
    return expr;
}

static NovaExpr* parse_unary_body(NovaParser* parser) {
    if (check(parser, TOK_NOT) || check(parser, TOK_MINUS) || check(parser, TOK_PLUS) || check(parser, TOK_TILDE)) {
        NovaTokenType op = parser->current.type;
        int line = parser->current.line;
        advance_tok(parser);
        if (!expr_depth_enter(parser)) return NULL;
        NovaExpr* right = parse_unary(parser);
        if (!right) {
            return NULL;
        }
        NovaExpr* u = new_expr(EXPR_UNARY, line);
        if (!u) {
            parser->had_error = 1;
            free_expr(right);
            return NULL;
        }
        u->as.unary.op = op;
        u->as.unary.right = right;
        return u;
    }
    return parse_power(parser);
}

static NovaExpr* parse_power_body(NovaParser* parser) {
    NovaExpr* expr = parse_call(parser);
    if (!expr) return NULL;
    if (match_tok(parser, TOK_CARET) || match_tok(parser, TOK_DSTAR)) { /* a ^ b 와 a ** b 는 같다 */
        int line = parser->previous.line;
        if (!expr_depth_enter(parser)) {
            free_expr(expr);
            return NULL;
        }
        NovaExpr* right = parse_power(parser);
        if (!right) {
            free_expr(expr);
            return NULL;
        }
        NovaExpr* bin = new_expr(EXPR_BINARY, line);
        if (!bin) {
            parser->had_error = 1;
            free_expr(expr);
            free_expr(right);
            return NULL;
        }
        bin->as.binary.op = TOK_CARET;
        bin->as.binary.left = expr;
        bin->as.binary.right = right;
        expr = bin;
    }
    return expr;
}

static NovaExpr* parse_call_body(NovaParser* parser) {
    NovaExpr* expr = parse_primary(parser);
    if (!expr) return NULL;
    for (;;) {
        if (match_tok(parser, TOK_LPAREN)) {
            int line = parser->previous.line;
            NovaExpr* call = new_expr(EXPR_CALL, line);
            if (!call) {
                parser->had_error = 1;
                free_expr(expr);
                return NULL;
            }
            call->as.call.callee = expr;
            if (!check(parser, TOK_RPAREN)) {
                int seen_kw = 0;
                do {
                    NovaArgExpansion expansion = NOVA_ARG_NORMAL;
                    if (match_tok(parser, TOK_DSTAR)) {
                        expansion = NOVA_ARG_SPREAD_KEYWORD;
                        seen_kw = 1;
                    } else if (match_tok(parser, TOK_STAR)) {
                        expansion = NOVA_ARG_SPREAD_POSITIONAL;
                    }
                    NovaExpr* arg = parse_expr(parser);
                    if (!arg || parser->had_error) {
                        free_expr(arg);
                        free_expr(call);
                        return NULL;
                    }

                    if (expansion == NOVA_ARG_NORMAL &&
                        arg->kind == EXPR_VAR && match_tok(parser, TOK_ASSIGN)) {
                        const char* kw_name = arg->as.ident.start;
                        int kw_len = arg->as.ident.length;
                        arg->as.ident.start = NULL;
                        arg->as.ident.length = 0;
                        free_expr(arg);

                        NovaExpr* val_expr = parse_expr(parser);
                        if (!val_expr || parser->had_error) {
                            free((void*)kw_name);
                            free_expr(val_expr);
                            free_expr(call);
                            return NULL;
                        }
                        seen_kw = 1;
                        call_add_arg(parser, call, val_expr, kw_name, kw_len,
                                     NOVA_ARG_NORMAL);
                        if (parser->had_error) {
                            free_expr(call);
                            return NULL;
                        }
                    } else {
                        if (seen_kw && expansion == NOVA_ARG_NORMAL) {
                            error_at(parser, &parser->previous,
                                     "Positional argument cannot follow keyword argument");
                            free_expr(arg);
                            free_expr(call);
                            return NULL;
                        }
                        call_add_arg(parser, call, arg, NULL, 0, expansion);
                        if (parser->had_error) {
                            free_expr(call);
                            return NULL;
                        }
                    }
                } while (match_tok(parser, TOK_COMMA));
            }
            consume(parser, TOK_RPAREN, "Expected ')' after arguments");
            if (parser->had_error) {
                free_expr(call);
                return NULL;
            }
            expr = call;
        } else if (match_tok(parser, TOK_LBRACKET)) {
            int line = parser->previous.line;
            NovaExpr* idx_expr = check(parser, TOK_COLON) ? NULL : parse_expr(parser);
            if (!idx_expr && parser->had_error) {
                free_expr(expr);
                return NULL;
            }
            if (match_tok(parser, TOK_COLON)) {
                /* 슬라이스 a[start:end:step] (각각 생략 가능) */
                NovaExpr* end_e = (check(parser, TOK_RBRACKET) || check(parser, TOK_COLON)) ? NULL : parse_expr(parser);
                NovaExpr* step_e = NULL;
                if (!parser->had_error && match_tok(parser, TOK_COLON) && !check(parser, TOK_RBRACKET)) {
                    step_e = parse_expr(parser);
                }
                if (!parser->had_error) consume(parser, TOK_RBRACKET, "Expected ']' after slice");
                NovaExpr* sl = parser->had_error ? NULL : new_expr(EXPR_SLICE, line);
                if (!sl) {
                    parser->had_error = 1;
                    free_expr(expr);
                    free_expr(idx_expr);
                    free_expr(end_e);
                    free_expr(step_e);
                    return NULL;
                }
                sl->as.slice.target = expr;
                sl->as.slice.start = idx_expr;
                sl->as.slice.end = end_e;
                sl->as.slice.step = step_e;
                expr = sl;
                continue;
            }
            if (!idx_expr) {
                error_at(parser, &parser->current, "Expected index");
                free_expr(expr);
                return NULL;
            }
            consume(parser, TOK_RBRACKET, "Expected ']' after index");
            if (parser->had_error) {
                free_expr(expr);
                free_expr(idx_expr);
                return NULL;
            }
            NovaExpr* index_node = new_expr(EXPR_INDEX, line);
            if (!index_node) {
                parser->had_error = 1;
                free_expr(expr);
                free_expr(idx_expr);
                return NULL;
            }
            index_node->as.index.target = expr;
            index_node->as.index.index = idx_expr;
            expr = index_node;
        } else if (match_tok(parser, TOK_DOT)) {
            int line = parser->previous.line;
            consume(parser, TOK_IDENT, "Expected property or method name after '.'");
            if (parser->had_error) {
                free_expr(expr);
                return NULL;
            }
            NovaToken prop_tok = parser->previous;
            NovaExpr* prop_node = new_expr(EXPR_GET_PROP, line);
            if (!prop_node) {
                parser->had_error = 1;
                free_expr(expr);
                return NULL;
            }
            prop_node->as.prop.target = expr;
            prop_node->as.prop.name_start = dup_token_str(prop_tok.start, prop_tok.length);
            prop_node->as.prop.name_length = prop_tok.length;
            if (!prop_node->as.prop.name_start) {
                parser->had_error = 1;
                free_expr(prop_node);
                return NULL;
            }
            expr = prop_node;
        } else {
            break;
        }
        /* a.b.c · f()() · x[0][0] 처럼 이어질 때마다 식 트리가 한 단계 깊어진다 */
        if (!expr_depth_enter(parser)) {
            free_expr(expr);
            return NULL;
        }
    }
    return expr;
}

/* f"..." 안의 {식} 하나를 따로 파싱 (괄호로 감싸서 공백 · 줄바꿈 무시) */
static NovaExpr* parse_sub_expr(NovaParser* parent, const char* text, int len, int line) {
    char* buf = (char*)malloc((size_t)len + 3);
    if (!buf) {
        parent->had_error = 1;
        return NULL;
    }
    buf[0] = '(';
    memcpy(buf + 1, text, (size_t)len);
    buf[len + 1] = ')';
    buf[len + 2] = '\0';
    NovaLexer lx;
    nova_lexer_init(&lx, buf);
    lx.line = line;
    NovaParser sub;
    nova_parser_init(&sub, &lx);
    sub.expr_depth = parent->expr_depth; /* f-string 안의 식도 바깥 깊이에 이어서 센다 */
    NovaExpr* e = sub.had_error ? NULL : parse_expr(&sub);
    if (e && !sub.had_error && sub.current.type != TOK_EOF && sub.current.type != TOK_NEWLINE) {
        error_at(&sub, &sub.current, "Unexpected text in f-string expression");
    }
    if (sub.had_error) {
        free_expr(e);
        e = NULL;
        parent->had_error = 1;
    }
    /* 식 안의 이름 · 문자열은 전부 복사해 두었으므로 buf 는 지워도 된다 */
    free(buf);
    return e;
}

static int fstring_push(NovaExpr* f, NovaExpr* part, char* spec) {
    NovaExpr** p = (NovaExpr**)realloc(f->as.fstring.parts, sizeof(NovaExpr*) * (size_t)(f->as.fstring.count + 1));
    if (!p) return 0;
    f->as.fstring.parts = p;
    char** sp = (char**)realloc(f->as.fstring.specs, sizeof(char*) * (size_t)(f->as.fstring.count + 1));
    if (!sp) return 0;
    f->as.fstring.specs = sp;
    f->as.fstring.parts[f->as.fstring.count] = part;
    f->as.fstring.specs[f->as.fstring.count] = spec;
    f->as.fstring.count++;
    return 1;
}

static NovaExpr* make_raw_string(const char* s, int len, int line) {
    NovaExpr* e = new_expr(EXPR_LITERAL_STRING, line);
    if (!e) return NULL;
    e->as.string_val.start = dup_token_str(s, len);
    e->as.string_val.length = len;
    if (!e->as.string_val.start) {
        free(e);
        return NULL;
    }
    return e;
}

/* f"P{p} {gap:.1f}초" → 글자 · 식 조각들. {{ }} 는 중괄호 글자 */
static NovaExpr* parse_fstring(NovaParser* parser, NovaToken tok) {
    const char* t = tok.start + 1; /* f 다음 */
    int n = tok.length - 1;
    int q = (n >= 6 && t[1] == t[0] && t[2] == t[0]) ? 3 : 1;
    const char* body = t + q;
    int blen = n - 2 * q;
    NovaExpr* f = new_expr(EXPR_FSTRING, tok.line);
    if (!f || blen < 0) {
        parser->had_error = 1;
        free(f);
        return NULL;
    }
    f->as.fstring.parts = NULL;
    f->as.fstring.specs = NULL;
    f->as.fstring.count = 0;

    char* lit = (char*)malloc((size_t)blen + 1);
    int litn = 0;
    int ok = lit != NULL;
    for (int i = 0; ok && i < blen;) {
        char c = body[i];
        if (c == '\\' && i + 1 < blen) { /* 이스케이프는 그대로 (실행할 때 풀림) */
            lit[litn++] = body[i++];
            lit[litn++] = body[i++];
            continue;
        }
        if (c == '{' && i + 1 < blen && body[i + 1] == '{') {
            lit[litn++] = '{';
            i += 2;
            continue;
        }
        if (c == '}' && i + 1 < blen && body[i + 1] == '}') {
            lit[litn++] = '}';
            i += 2;
            continue;
        }
        if (c == '}') {
            error_at(parser, &tok, "Single '}' in f-string (use '}}')");
            ok = 0;
            break;
        }
        if (c != '{') {
            lit[litn++] = c;
            i++;
            continue;
        }
        /* {식[:형식]} 끝 찾기 (괄호 · 문자열 안의 } : 는 건너뜀) */
        int j = i + 1, depth = 0, colon = -1;
        char inq = 0;
        for (; j < blen; j++) {
            char d = body[j];
            if (inq) {
                if (d == '\\') j++;
                else if (d == inq) inq = 0;
                continue;
            }
            if (d == '"' || d == '\'') inq = d;
            else if (d == '(' || d == '[' || d == '{') depth++;
            else if (d == ')' || d == ']') depth--;
            else if (d == '}') {
                if (depth == 0) break;
                depth--;
            } else if (d == ':' && depth == 0 && colon < 0) colon = j;
        }
        if (j >= blen) {
            error_at(parser, &tok, "Unclosed '{' in f-string");
            ok = 0;
            break;
        }
        if (litn > 0) {
            NovaExpr* le = make_raw_string(lit, litn, tok.line);
            if (!le || !fstring_push(f, le, NULL)) {
                free_expr(le);
                ok = 0;
                break;
            }
            litn = 0;
        }
        int eend = colon >= 0 ? colon : j;
        NovaExpr* e = parse_sub_expr(parser, body + i + 1, eend - (i + 1), tok.line);
        char* spec = colon >= 0 ? dup_token_str(body + colon + 1, j - colon - 1) : NULL;
        if (!e || !fstring_push(f, e, spec)) {
            free_expr(e);
            free(spec);
            ok = 0;
            break;
        }
        i = j + 1;
    }
    if (ok && litn > 0) {
        NovaExpr* le = make_raw_string(lit, litn, tok.line);
        if (!le || !fstring_push(f, le, NULL)) {
            free_expr(le);
            ok = 0;
        }
    }
    free(lit);
    if (!ok) {
        parser->had_error = 1;
        free_expr(f);
        return NULL;
    }
    return f;
}

static NovaExpr* parse_comp_rest(NovaParser* parser, NovaExpr* key, NovaExpr* elem, int line,
                                 NovaTokenType close, const char* close_msg);

static NovaExpr* parse_listcomp_rest(NovaParser* parser, NovaExpr* elem, int line) {
    return parse_comp_rest(parser, NULL, elem, line, TOK_RBRACKET, "Expected ']' after list comprehension");
}

static NovaExpr* parse_comp_rest(NovaParser* parser, NovaExpr* key, NovaExpr* elem, int line,
                                 NovaTokenType close, const char* close_msg) {
    NovaExpr* lc = new_expr(EXPR_LISTCOMP, line);
    if (!lc) {
        parser->had_error = 1;
        free_expr(key);
        free_expr(elem);
        return NULL;
    }
    memset(&lc->as.listcomp, 0, sizeof lc->as.listcomp);
    lc->as.listcomp.elem = elem;
    lc->as.listcomp.key = key;
    advance_tok(parser); /* for */
    do {
        consume(parser, TOK_IDENT, "Expected variable name after 'for'");
        if (parser->had_error) break;
        int n = lc->as.listcomp.var_count;
        const char** v = (const char**)realloc((void*)lc->as.listcomp.vars, sizeof(char*) * (size_t)(n + 1));
        if (!v) {
            parser->had_error = 1;
            break;
        }
        lc->as.listcomp.vars = v;
        int* l = (int*)realloc(lc->as.listcomp.var_lens, sizeof(int) * (size_t)(n + 1));
        if (!l) {
            parser->had_error = 1;
            break;
        }
        lc->as.listcomp.var_lens = l;
        lc->as.listcomp.vars[n] = dup_token_str(parser->previous.start, parser->previous.length);
        lc->as.listcomp.var_lens[n] = parser->previous.length;
        lc->as.listcomp.var_count = n + 1;
    } while (match_tok(parser, TOK_COMMA));
    if (!parser->had_error) consume(parser, TOK_IN, "Expected 'in' in list comprehension");
    if (!parser->had_error) lc->as.listcomp.iter = parse_or(parser);
    if (!parser->had_error && match_tok(parser, TOK_IF)) lc->as.listcomp.cond = parse_or(parser);
    if (!parser->had_error) consume(parser, close, close_msg);
    if (parser->had_error) {
        free_expr(lc);
        return NULL;
    }
    return lc;
}

static NovaExpr* parse_primary(NovaParser* parser) {
    NovaToken tok = parser->current;

    if (match_tok(parser, TOK_NUMBER)) {
        NovaExpr* expr = new_expr(EXPR_LITERAL_NUMBER, tok.line);
        if (!expr) {
            parser->had_error = 1;
            return NULL;
        }
        expr->as.number_val = strtod(tok.start, NULL);
        return expr;
    }

    if (match_tok(parser, TOK_FSTRING)) {
        return parse_fstring(parser, tok);
    }

    if (match_tok(parser, TOK_STRING)) {
        NovaExpr* expr = new_expr(EXPR_LITERAL_STRING, tok.line);
        if (!expr) {
            parser->had_error = 1;
            return NULL;
        }
        /* "..." · '...' · """...""" */
        int q = (tok.length >= 6 && tok.start[1] == tok.start[0] && tok.start[2] == tok.start[0]) ? 3 : 1;
        int len = tok.length >= 2 * q ? tok.length - 2 * q : 0;
        const char* raw = tok.length >= 2 * q ? (tok.start + q) : tok.start;
        expr->as.string_val.start = dup_token_str(raw, len);
        expr->as.string_val.length = len;
        if (!expr->as.string_val.start) {
            parser->had_error = 1;
            free(expr);
            return NULL;
        }
        return expr;
    }

    if (match_tok(parser, TOK_TRUE)) {
        NovaExpr* expr = new_expr(EXPR_LITERAL_BOOL, tok.line);
        if (!expr) {
            parser->had_error = 1;
            return NULL;
        }
        expr->as.bool_val = 1;
        return expr;
    }

    if (match_tok(parser, TOK_FALSE)) {
        NovaExpr* expr = new_expr(EXPR_LITERAL_BOOL, tok.line);
        if (!expr) {
            parser->had_error = 1;
            return NULL;
        }
        expr->as.bool_val = 0;
        return expr;
    }

    if (match_tok(parser, TOK_NONE)) {
        NovaExpr* expr = new_expr(EXPR_LITERAL_NONE, tok.line);
        if (!expr) {
            parser->had_error = 1;
            return NULL;
        }
        return expr;
    }

    if (token_is_ident_named(&parser->current, "super") && parser->cur_class && parser->cur_self &&
        peek_next_type(parser) == TOK_LPAREN) {
        /* super() → 지금 클래스의 부모에서 메서드를 찾는다 (self 에 묶어서) */
        int line = parser->current.line;
        advance_tok(parser);
        advance_tok(parser); /* ( */
        consume(parser, TOK_RPAREN, "super() takes no arguments");
        if (parser->had_error) return NULL;
        NovaExpr* e = new_expr(EXPR_SUPER, line);
        if (!e) {
            parser->had_error = 1;
            return NULL;
        }
        e->as.super_ref.class_name = dup_token_str(parser->cur_class, parser->cur_class_len);
        e->as.super_ref.class_len = parser->cur_class_len;
        e->as.super_ref.self_name = dup_token_str(parser->cur_self, parser->cur_self_len);
        e->as.super_ref.self_len = parser->cur_self_len;
        return e;
    }
    if (match_tok(parser, TOK_IDENT)) {
        NovaExpr* expr = new_expr(EXPR_VAR, tok.line);
        if (!expr) {
            parser->had_error = 1;
            return NULL;
        }
        expr->as.ident.start = dup_token_str(tok.start, tok.length);
        expr->as.ident.length = tok.length;
        if (!expr->as.ident.start) {
            parser->had_error = 1;
            free(expr);
            return NULL;
        }
        return expr;
    }

    if (match_tok(parser, TOK_LBRACE)) {
        /* dict: {키: 값, ...} (마지막 쉼표 · 여러 줄 가능) */
        int line = parser->previous.line;
        NovaExpr* d = new_list_expr(line);
        if (!d) {
            parser->had_error = 1;
            return NULL;
        }
        d->kind = EXPR_DICT;
        while (!check(parser, TOK_RBRACE) && !parser->had_error) {
            NovaExpr* k = parse_expr(parser);
            if (!k || parser->had_error) {
                free_expr(k);
                break;
            }
            list_expr_add_item(parser, d, k);
            consume(parser, TOK_COLON, "Expected ':' after dict key");
            if (parser->had_error) break;
            NovaExpr* v = parse_expr(parser);
            if (!v || parser->had_error) {
                free_expr(v);
                break;
            }
            if (d->as.list_literal.count == 1 && check(parser, TOK_FOR)) {
                /* dict 내포: {키: 값 for 변수 in 대상 if 조건} */
                d->as.list_literal.count = 0; /* 키 식은 내포가 가져간다 */
                free_expr(d);
                return parse_comp_rest(parser, k, v, line, TOK_RBRACE, "Expected '}' after dict comprehension");
            }
            list_expr_add_item(parser, d, v);
            if (!match_tok(parser, TOK_COMMA)) break;
        }
        if (!parser->had_error) consume(parser, TOK_RBRACE, "Expected '}' after dict");
        if (parser->had_error) {
            free_expr(d);
            return NULL;
        }
        return d;
    }

    if (match_tok(parser, TOK_LBRACKET)) {
        int line = parser->previous.line;
        NovaExpr* list_expr = new_list_expr(line);
        if (!list_expr) {
            parser->had_error = 1;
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
                if (list_expr->as.list_literal.count == 0 && check(parser, TOK_FOR)) {
                    /* [식 for 변수(, 변수) in 목록 if 조건] */
                    free_expr(list_expr);
                    return parse_listcomp_rest(parser, elem, line);
                }
                list_expr_add_item(parser, list_expr, elem);
                if (parser->had_error) {
                    free_expr(list_expr);
                    return NULL;
                }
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
        if (!expr) return NULL;
        consume(parser, TOK_RPAREN, "Expected ')' after expression");
        if (parser->had_error) {
            free_expr(expr);
            return NULL;
        }
        return expr;
    }

    error_at(parser, &tok, "Expected expression");
    return NULL;
}

/* --- Statement & Indented Block Parsing --- */

static NovaStmt* parse_statement(NovaParser* parser);

static NovaStmt* parse_indented_block(NovaParser* parser) {
    int line = parser->current.line;
    NovaStmt* block = new_stmt(STMT_BLOCK, line);
    if (!block) {
        parser->had_error = 1;
        return NULL;
    }

    if (!check(parser, TOK_NEWLINE)) {
        /* 한 줄 블록: if x: print(1) (간단한 문장 하나만) */
        switch (parser->current.type) {
            case TOK_EOF: case TOK_IF: case TOK_WHILE: case TOK_FOR: case TOK_MAKE: case TOK_CLASS: case TOK_TRY:
            case TOK_ELSE: case TOK_ELIF: case TOK_CATCH: case TOK_FINALLY: case TOK_INDENT: case TOK_DEDENT:
                error_at(parser, &parser->current, "Expected newline before indented block");
                break;
            default: {
                NovaStmt* only = parse_statement(parser);
                block_add_stmt(parser, block, only);
                break;
            }
        }
        if (parser->had_error) {
            nova_free_stmt(block);
            return NULL;
        }
        while (match_tok(parser, TOK_NEWLINE)) {
        }
        return block;
    }
    consume(parser, TOK_NEWLINE, "Expected newline before indented block");
    if (parser->had_error) {
        nova_free_stmt(block);
        return NULL;
    }
    while (match_tok(parser, TOK_NEWLINE)) {
    }
    consume(parser, TOK_INDENT, "Expected indented block");
    if (parser->had_error) {
        nova_free_stmt(block);
        return NULL;
    }

    while (!check(parser, TOK_DEDENT) && !check(parser, TOK_EOF)) {
        if (match_tok(parser, TOK_NEWLINE)) {
            continue;
        }
        NovaStmt* stmt = parse_statement(parser);
        block_add_stmt(parser, block, stmt);
        if (parser->had_error) {
            synchronize_stmt(parser);
            while (!check(parser, TOK_DEDENT) && !check(parser, TOK_EOF)) {
                advance_tok(parser);
            }
            break;
        }
    }

    if (!parser->had_error) {
        consume(parser, TOK_DEDENT, "Expected dedent at end of block");
    } else if (check(parser, TOK_DEDENT)) {
        advance_tok(parser);
    }
    if (parser->had_error) {
        nova_free_stmt(block);
        return NULL;
    }
    return block;
}

/* elif 는 if 안의 if 로 이어 붙여서, 아주 긴 사슬은 실행 · 해제할 때 재귀가 깊어진다 */
#ifndef NOVA_MAX_ELIF_CHAIN
#define NOVA_MAX_ELIF_CHAIN 1000
#endif

/* if 문 하나를 (조건, 몸체)까지 읽는다. elif · else 는 부르는 쪽이 붙인다 */
static NovaStmt* parse_if_head(NovaParser* parser) {
    int line = parser->previous.line;
    NovaStmt* stmt = new_stmt(STMT_IF, line);
    if (!stmt) {
        parser->had_error = 1;
        return NULL;
    }
    stmt->as.if_stmt.condition = parse_expr(parser);
    if (!stmt->as.if_stmt.condition || parser->had_error) {
        nova_free_stmt(stmt);
        return NULL;
    }
    consume(parser, TOK_COLON, "Expected ':' after if/elif condition");
    if (parser->had_error) {
        nova_free_stmt(stmt);
        return NULL;
    }
    stmt->as.if_stmt.then_branch = parse_indented_block(parser);
    if (!stmt->as.if_stmt.then_branch || parser->had_error) {
        nova_free_stmt(stmt);
        return NULL;
    }
    return stmt;
}

/* elif 는 else 자리에 든 if 로 만든다. 재귀 대신 반복으로 이어 붙여 elif 가 많아도 C 스택을 안 쓴다 */
static NovaStmt* parse_if_stmt(NovaParser* parser) {
    NovaStmt* head = parse_if_head(parser);
    if (!head) return NULL;
    NovaStmt* tail = head;
    int elif_count = 0;
    while (match_tok(parser, TOK_ELIF)) {
        if (elif_count >= NOVA_MAX_ELIF_CHAIN) {
            error_at(parser, &parser->previous, "Too many elif branches in one if statement");
            nova_free_stmt(head);
            return NULL;
        }
        elif_count++;
        NovaStmt* next = parse_if_head(parser);
        if (!next || parser->had_error) {
            nova_free_stmt(next);
            nova_free_stmt(head);
            return NULL;
        }
        tail->as.if_stmt.else_branch = next;
        tail = next;
    }
    if (match_tok(parser, TOK_ELSE)) {
        consume(parser, TOK_COLON, "Expected ':' after else");
        if (parser->had_error) {
            nova_free_stmt(head);
            return NULL;
        }
        tail->as.if_stmt.else_branch = parse_indented_block(parser);
        if (!tail->as.if_stmt.else_branch || parser->had_error) {
            nova_free_stmt(head);
            return NULL;
        }
    }
    return head;
}

static NovaStmt* parse_while_stmt(NovaParser* parser) {
    int line = parser->previous.line;
    NovaStmt* stmt = new_stmt(STMT_WHILE, line);
    if (!stmt) {
        parser->had_error = 1;
        return NULL;
    }
    stmt->as.while_stmt.condition = parse_expr(parser);
    if (!stmt->as.while_stmt.condition || parser->had_error) {
        nova_free_stmt(stmt);
        return NULL;
    }
    consume(parser, TOK_COLON, "Expected ':' after while condition");
    if (parser->had_error) {
        nova_free_stmt(stmt);
        return NULL;
    }
    stmt->as.while_stmt.body = parse_indented_block(parser);
    if (!stmt->as.while_stmt.body || parser->had_error) {
        nova_free_stmt(stmt);
        return NULL;
    }
    return stmt;
}

static NovaStmt* parse_for_stmt(NovaParser* parser) {
    int line = parser->previous.line;
    consume(parser, TOK_IDENT, "Expected loop variable name after 'for'");
    if (parser->had_error) return NULL;
    NovaToken var_tok = parser->previous;
    /* for a, b in ...: 나머지 변수 */
    NovaToken more[16];
    int nmore = 0;
    while (match_tok(parser, TOK_COMMA)) {
        consume(parser, TOK_IDENT, "Expected loop variable name after ','");
        if (parser->had_error) return NULL;
        if (nmore >= 16) {
            error_at(parser, &parser->previous, "Too many loop variables");
            return NULL;
        }
        more[nmore++] = parser->previous;
    }

    consume(parser, TOK_IN, "Expected 'in' after loop variable");
    if (parser->had_error) return NULL;

    NovaExpr* start_or_iter = parse_expr(parser);
    if (!start_or_iter || parser->had_error) {
        free_expr(start_or_iter);
        return NULL;
    }

    int is_to_range = nmore == 0 && match_tok(parser, TOK_TO);
    NovaExpr* range_end = NULL;
    if (is_to_range) {
        range_end = parse_expr(parser);
        if (!range_end || parser->had_error) {
            free_expr(start_or_iter);
            free_expr(range_end);
            return NULL;
        }
    }

    consume(parser, TOK_COLON, "Expected ':' after for header");
    if (parser->had_error) {
        free_expr(start_or_iter);
        free_expr(range_end);
        return NULL;
    }

    NovaStmt* body = parse_indented_block(parser);
    if (!body || parser->had_error) {
        free_expr(start_or_iter);
        free_expr(range_end);
        nova_free_stmt(body);
        return NULL;
    }

    NovaStmt* stmt = new_stmt(is_to_range ? STMT_FOR_RANGE : STMT_FOR, line);
    if (!stmt) {
        parser->had_error = 1;
        free_expr(start_or_iter);
        free_expr(range_end);
        nova_free_stmt(body);
        return NULL;
    }

    if (is_to_range) {
        stmt->as.for_range.var_start = dup_token_str(var_tok.start, var_tok.length);
        stmt->as.for_range.var_length = var_tok.length;
        stmt->as.for_range.start_expr = start_or_iter;
        stmt->as.for_range.end_expr = range_end;
        stmt->as.for_range.inclusive = 1;
        stmt->as.for_range.body = body;
        if (!stmt->as.for_range.var_start) {
            parser->had_error = 1;
            nova_free_stmt(stmt);
            return NULL;
        }
    } else {
        stmt->as.for_stmt.var_start = dup_token_str(var_tok.start, var_tok.length);
        stmt->as.for_stmt.var_length = var_tok.length;
        stmt->as.for_stmt.iterable = start_or_iter;
        stmt->as.for_stmt.body = body;
        stmt->as.for_stmt.more_vars = NULL;
        stmt->as.for_stmt.more_lens = NULL;
        stmt->as.for_stmt.more_count = 0;
        if (nmore > 0) {
            stmt->as.for_stmt.more_vars = (const char**)calloc((size_t)nmore, sizeof(char*));
            stmt->as.for_stmt.more_lens = (int*)calloc((size_t)nmore, sizeof(int));
            if (!stmt->as.for_stmt.more_vars || !stmt->as.for_stmt.more_lens) {
                parser->had_error = 1;
                nova_free_stmt(stmt);
                return NULL;
            }
            stmt->as.for_stmt.more_count = nmore;
            for (int i = 0; i < nmore; i++) {
                stmt->as.for_stmt.more_vars[i] = dup_token_str(more[i].start, more[i].length);
                stmt->as.for_stmt.more_lens[i] = more[i].length;
            }
        }
        if (!stmt->as.for_stmt.var_start) {
            parser->had_error = 1;
            nova_free_stmt(stmt);
            return NULL;
        }
    }

    return stmt;
}

static NovaStmt* parse_make_func(NovaParser* parser) {
    int line = parser->previous.line;
    consume(parser, TOK_IDENT, "Expected function name after 'make'");
    if (parser->had_error) return NULL;
    NovaToken name_tok = parser->previous;

    NovaStmt* stmt = new_stmt(STMT_FUNC_DEF, line);
    if (!stmt) {
        parser->had_error = 1;
        return NULL;
    }
    stmt->as.func_def.name_start = dup_token_str(name_tok.start, name_tok.length);
    stmt->as.func_def.name_length = name_tok.length;
    if (!stmt->as.func_def.name_start) {
        parser->had_error = 1;
        nova_free_stmt(stmt);
        return NULL;
    }

    consume(parser, TOK_LPAREN, "Expected '(' after function name");
    if (parser->had_error) {
        nova_free_stmt(stmt);
        return NULL;
    }
    if (!parse_param_list_tail(parser, TOK_RPAREN,
                               &stmt->as.func_def.params,
                               &stmt->as.func_def.param_lengths,
                               &stmt->as.func_def.default_values,
                               &stmt->as.func_def.param_count,
                               &stmt->as.func_def.vararg_name,
                               &stmt->as.func_def.vararg_len,
                               &stmt->as.func_def.kwarg_name,
                               &stmt->as.func_def.kwarg_len)) {
        nova_free_stmt(stmt);
        return NULL;
    }
    consume(parser, TOK_RPAREN, "Expected ')' after parameters");
    if (parser->had_error) {
        nova_free_stmt(stmt);
        return NULL;
    }
    consume(parser, TOK_COLON, "Expected ':' after function header");
    if (parser->had_error) {
        nova_free_stmt(stmt);
        return NULL;
    }
    /* 메서드면 몸통 안의 super() 가 쓸 self 이름 (안쪽 함수에는 안 넘김) */
    int is_method = parser->next_is_method;
    parser->next_is_method = 0;
    const char* saved_self = parser->cur_self;
    int saved_self_len = parser->cur_self_len;
    if (is_method && stmt->as.func_def.param_count > 0) {
        parser->cur_self = stmt->as.func_def.params[0];
        parser->cur_self_len = stmt->as.func_def.param_lengths[0];
    } else if (!is_method) {
        parser->cur_self = NULL;
        parser->cur_self_len = 0;
    }
    stmt->as.func_def.body = parse_indented_block(parser);
    parser->cur_self = saved_self;
    parser->cur_self_len = saved_self_len;
    if (!stmt->as.func_def.body || parser->had_error) {
        nova_free_stmt(stmt);
        return NULL;
    }
    return stmt;
}

static NovaStmt* parse_simple_or_assign(NovaParser* parser);

static NovaStmt* parse_class_stmt(NovaParser* parser) {
    int line = parser->previous.line;
    consume(parser, TOK_IDENT, "Expected class name after 'class'");
    if (parser->had_error) return NULL;
    NovaToken name_tok = parser->previous;

    NovaStmt* stmt = new_stmt(STMT_CLASS_DEF, line);
    if (!stmt) {
        parser->had_error = 1;
        return NULL;
    }
    stmt->as.class_def.name_start = dup_token_str(name_tok.start, name_tok.length);
    stmt->as.class_def.name_length = name_tok.length;
    if (!stmt->as.class_def.name_start) {
        parser->had_error = 1;
        nova_free_stmt(stmt);
        return NULL;
    }

    if (match_tok(parser, TOK_LPAREN)) {
        /* class B(A): 상속 */
        stmt->as.class_def.base = parse_expr(parser);
        if (!parser->had_error) consume(parser, TOK_RPAREN, "Expected ')' after base class");
        if (parser->had_error) {
            nova_free_stmt(stmt);
            return NULL;
        }
    }
    consume(parser, TOK_COLON, "Expected ':' after class name");
    if (parser->had_error) {
        nova_free_stmt(stmt);
        return NULL;
    }

    if (match_tok(parser, TOK_PASS)) { /* class A: pass */
        while (match_tok(parser, TOK_NEWLINE)) {
        }
        return stmt;
    }
    consume(parser, TOK_NEWLINE, "Expected newline after class header");
    if (parser->had_error) {
        nova_free_stmt(stmt);
        return NULL;
    }
    while (match_tok(parser, TOK_NEWLINE)) {
    }
    consume(parser, TOK_INDENT, "Expected indented class body");
    if (parser->had_error) {
        nova_free_stmt(stmt);
        return NULL;
    }

    while (!check(parser, TOK_DEDENT) && !check(parser, TOK_EOF)) {
        if (match_tok(parser, TOK_NEWLINE)) {
            continue;
        }
        if (match_tok(parser, TOK_PASS)) { /* 빈 클래스: class Mid(Base): pass */
            continue;
        }
        if (check(parser, TOK_STRING)) { /* 클래스 설명 문자열 */
            advance_tok(parser);
            continue;
        }
        if (match_tok(parser, TOK_MAKE)) {
            const char* saved_cls = parser->cur_class;
            int saved_len = parser->cur_class_len;
            parser->cur_class = stmt->as.class_def.name_start;
            parser->cur_class_len = stmt->as.class_def.name_length;
            parser->next_is_method = 1;
            NovaStmt* method = parse_make_func(parser);
            parser->cur_class = saved_cls;
            parser->cur_class_len = saved_len;
            if (!method || parser->had_error) {
                nova_free_stmt(method);
                nova_free_stmt(stmt);
                return NULL;
            }
            int idx = stmt->as.class_def.method_count;
            NovaStmt** next_methods = (NovaStmt**)realloc(
                stmt->as.class_def.methods, sizeof(NovaStmt*) * (size_t)(idx + 1));
            if (!next_methods) {
                parser->had_error = 1;
                nova_free_stmt(method);
                nova_free_stmt(stmt);
                return NULL;
            }
            stmt->as.class_def.methods = next_methods;
            stmt->as.class_def.methods[idx] = method;
            stmt->as.class_def.method_count++;
        } else if (check(parser, TOK_IDENT) && peek_next_type(parser) == TOK_ASSIGN) {
            /* 클래스 변수: 이름 = 값 */
            NovaStmt* var = parse_simple_or_assign(parser);
            if (var && !parser->had_error && var->kind != STMT_ASSIGN) {
                error_at(parser, &parser->previous, "Class variables are written one per line: name = value");
            }
            int idx = stmt->as.class_def.var_count;
            NovaStmt** next_vars = var && !parser->had_error
                ? (NovaStmt**)realloc(stmt->as.class_def.vars, sizeof(NovaStmt*) * (size_t)(idx + 1)) : NULL;
            if (!next_vars) {
                parser->had_error = 1;
                nova_free_stmt(var);
                nova_free_stmt(stmt);
                return NULL;
            }
            stmt->as.class_def.vars = next_vars;
            stmt->as.class_def.vars[idx] = var;
            stmt->as.class_def.var_count++;
        } else {
            error_at(parser, &parser->current, "Expected 'make' method or 'name = value' inside class body");
            nova_free_stmt(stmt);
            return NULL;
        }
    }

    consume(parser, TOK_DEDENT, "Expected dedent at end of class body");
    if (parser->had_error) {
        nova_free_stmt(stmt);
        return NULL;
    }
    return stmt;
}

static NovaStmt* parse_try_catch_stmt(NovaParser* parser) {
    int line = parser->previous.line;
    NovaStmt* stmt = new_stmt(STMT_TRY_CATCH, line);
    if (!stmt) {
        parser->had_error = 1;
        return NULL;
    }

    consume(parser, TOK_COLON, "Expected ':' after 'try'");
    if (parser->had_error) {
        nova_free_stmt(stmt);
        return NULL;
    }

    stmt->as.try_catch.try_block = parse_indented_block(parser);
    if (!stmt->as.try_catch.try_block || parser->had_error) {
        nova_free_stmt(stmt);
        return NULL;
    }

    if (!match_tok(parser, TOK_CATCH)) {
        /* try: ... finally: ... (catch 없이) */
        consume(parser, TOK_FINALLY, "Expected 'catch' or 'finally' block after 'try'");
        if (parser->had_error) {
            nova_free_stmt(stmt);
            return NULL;
        }
        goto parse_finally;
    }

    if (match_tok(parser, TOK_IDENT)) {
        NovaToken err_tok = parser->previous;
        stmt->as.try_catch.err_var_start = dup_token_str(err_tok.start, err_tok.length);
        stmt->as.try_catch.err_var_length = err_tok.length;
        if (!stmt->as.try_catch.err_var_start) {
            parser->had_error = 1;
            nova_free_stmt(stmt);
            return NULL;
        }
    }

    consume(parser, TOK_COLON, "Expected ':' after 'catch'");
    if (parser->had_error) {
        nova_free_stmt(stmt);
        return NULL;
    }

    stmt->as.try_catch.catch_block = parse_indented_block(parser);
    if (!stmt->as.try_catch.catch_block || parser->had_error) {
        nova_free_stmt(stmt);
        return NULL;
    }

    if (!match_tok(parser, TOK_FINALLY)) return stmt;
parse_finally:
    consume(parser, TOK_COLON, "Expected ':' after 'finally'");
    if (parser->had_error) {
        nova_free_stmt(stmt);
        return NULL;
    }
    stmt->as.try_catch.finally_block = parse_indented_block(parser);
    if (!stmt->as.try_catch.finally_block || parser->had_error) {
        nova_free_stmt(stmt);
        return NULL;
    }
    return stmt;
}

static NovaStmt* parse_global_stmt(NovaParser* parser) {
    int line = parser->previous.line;
    NovaStmt* stmt = new_stmt(STMT_GLOBAL, line);
    if (!stmt) {
        parser->had_error = 1;
        return NULL;
    }

    do {
        consume(parser, TOK_IDENT, "Expected variable name after 'global'");
        if (parser->had_error) {
            nova_free_stmt(stmt);
            return NULL;
        }
        NovaToken ident = parser->previous;
        if (!global_stmt_add_name(parser, stmt, ident.start, ident.length)) {
            nova_free_stmt(stmt);
            return NULL;
        }
    } while (match_tok(parser, TOK_COMMA));

    if (check(parser, TOK_NEWLINE)) {
        advance_tok(parser);
    }
    return stmt;
}

static NovaStmt* parse_return_stmt(NovaParser* parser) {
    int line = parser->previous.line;
    NovaStmt* stmt = new_stmt(STMT_RETURN, line);
    if (!stmt) {
        parser->had_error = 1;
        return NULL;
    }
    if (!check(parser, TOK_NEWLINE) && !check(parser, TOK_EOF) && !check(parser, TOK_DEDENT)) {
        stmt->as.return_value = parse_expr(parser);
        /* return a, b → 리스트 (받는 쪽에서 x, y = f() 로 푼다) */
        if (stmt->as.return_value && !parser->had_error) {
            stmt->as.return_value = parse_tuple_rest(parser, stmt->as.return_value);
        }
        if (!stmt->as.return_value || parser->had_error) {
            nova_free_stmt(stmt);
            return NULL;
        }
    }
    if (check(parser, TOK_NEWLINE)) {
        advance_tok(parser);
    }
    return stmt;
}

static NovaStmt* parse_break_stmt(NovaParser* parser) {
    int line = parser->previous.line;
    NovaStmt* stmt = new_stmt(STMT_BREAK, line);
    if (!stmt) {
        parser->had_error = 1;
        return NULL;
    }
    if (check(parser, TOK_NEWLINE)) {
        advance_tok(parser);
    }
    return stmt;
}

static NovaStmt* parse_continue_stmt(NovaParser* parser) {
    int line = parser->previous.line;
    NovaStmt* stmt = new_stmt(STMT_CONTINUE, line);
    if (!stmt) {
        parser->had_error = 1;
        return NULL;
    }
    if (check(parser, TOK_NEWLINE)) {
        advance_tok(parser);
    }
    return stmt;
}

static NovaStmt* parse_pass_stmt(NovaParser* parser) {
    int line = parser->previous.line;
    NovaStmt* stmt = new_stmt(STMT_PASS, line);
    if (!stmt) {
        parser->had_error = 1;
        return NULL;
    }
    if (check(parser, TOK_NEWLINE)) {
        advance_tok(parser);
    }
    return stmt;
}

/* a, b 처럼 쉼표로 이어진 식들 → 리스트 식 (first 는 이미 파싱한 첫 식) */
static NovaExpr* parse_tuple_rest(NovaParser* parser, NovaExpr* first) {
    if (!check(parser, TOK_COMMA)) return first;
    NovaExpr* list = new_list_expr(first->line);
    if (!list) {
        parser->had_error = 1;
        free_expr(first);
        return NULL;
    }
    list_expr_add_item(parser, list, first);
    while (match_tok(parser, TOK_COMMA)) {
        if (check(parser, TOK_NEWLINE) || check(parser, TOK_EOF)) break; /* a, b, */
        NovaExpr* e = parse_expr(parser);
        if (!e || parser->had_error) {
            free_expr(e);
            free_expr(list);
            return NULL;
        }
        list_expr_add_item(parser, list, e);
    }
    return list;
}

/* 이름 = 값 문장 하나. name 식의 이름을 가져가고 name 은 해제한다. 실패하면 둘 다 해제하고 NULL */
static NovaStmt* make_name_assign(NovaParser* parser, NovaExpr* name, NovaExpr* value, int line) {
    NovaStmt* st = name && value ? new_stmt(STMT_ASSIGN, line) : NULL;
    if (!st) {
        parser->had_error = 1;
        free_expr(name);
        free_expr(value);
        return NULL;
    }
    st->as.assign.name_start = name->as.ident.start;
    st->as.assign.name_length = name->as.ident.length;
    name->as.ident.start = NULL;
    name->as.ident.length = 0;
    free_expr(name);
    st->as.assign.op = TOK_ASSIGN;
    st->as.assign.value = value;
    return st;
}

/* a = b = 0 : 값은 한 번만 계산한다 → { a = 0; b = a } (Python 처럼 왼쪽부터) */
static NovaStmt* parse_chained_assign(NovaParser* parser, NovaExpr* first, NovaExpr* second, int line) {
    NovaExpr* names[16];
    int n = 0;
    names[n++] = first;
    NovaExpr* value = second;
    while (match_tok(parser, TOK_ASSIGN)) {
        if (value->kind != EXPR_VAR || n >= 16) {
            error_at(parser, &parser->previous, "Chained assignment (a = b = value) works with plain variable names");
            break;
        }
        names[n++] = value;
        value = parse_expr(parser);
        if (!value || parser->had_error) break;
    }
    NovaStmt* block = !parser->had_error && value ? new_stmt(STMT_BLOCK, line) : NULL;
    if (!block) {
        parser->had_error = 1;
        free_expr(value);
        for (int i = 0; i < n; i++) free_expr(names[i]);
        return NULL;
    }
    for (int i = 0; i < n; i++) {
        NovaExpr* v = value;
        if (i > 0) {
            /* 앞에서 대입한 첫 이름을 읽는다 */
            const NovaStmt* head = block->as.block.items[0];
            v = new_expr(EXPR_VAR, line);
            if (v) {
                v->as.ident.start = dup_token_str(head->as.assign.name_start, head->as.assign.name_length);
                v->as.ident.length = head->as.assign.name_length;
                if (!v->as.ident.start) {
                    free_expr(v);
                    v = NULL;
                }
            }
        }
        NovaStmt* st = make_name_assign(parser, names[i], v, line);
        if (st) block_add_stmt(parser, block, st);
        if (parser->had_error) {
            for (int k = i + 1; k < n; k++) free_expr(names[k]);
            nova_free_stmt(block);
            return NULL;
        }
    }
    if (check(parser, TOK_NEWLINE)) advance_tok(parser);
    return block;
}

static NovaStmt* parse_simple_or_assign(NovaParser* parser) {
    int line = parser->current.line;
    NovaExpr* expr = parse_expr(parser);
    if (!expr) return NULL;

    /* a, b = 1, 2  ·  a, b = b, a  ·  x, y = pair */
    if (expr->kind == EXPR_VAR && check(parser, TOK_COMMA)) {
        NovaExpr* targets[32];
        int nt = 0;
        targets[nt++] = expr;
        while (match_tok(parser, TOK_COMMA)) {
            NovaExpr* t = parse_expr(parser);
            if (!t || parser->had_error || t->kind != EXPR_VAR || nt >= 32) {
                if (t && !parser->had_error) error_at(parser, &parser->previous, "Can only unpack into plain variable names");
                free_expr(t);
                for (int i = 0; i < nt; i++) free_expr(targets[i]);
                parser->had_error = 1;
                return NULL;
            }
            targets[nt++] = t;
        }
        consume(parser, TOK_ASSIGN, "Expected '=' after variable list");
        NovaExpr* value = parser->had_error ? NULL : parse_expr(parser);
        if (value && !parser->had_error) value = parse_tuple_rest(parser, value);
        NovaStmt* st = (value && !parser->had_error) ? new_stmt(STMT_MULTI_ASSIGN, line) : NULL;
        if (!st) {
            parser->had_error = 1;
            free_expr(value);
            for (int i = 0; i < nt; i++) free_expr(targets[i]);
            return NULL;
        }
        st->as.multi_assign.names = (const char**)calloc((size_t)nt, sizeof(char*));
        st->as.multi_assign.lens = (int*)calloc((size_t)nt, sizeof(int));
        st->as.multi_assign.count = nt;
        st->as.multi_assign.value = value;
        for (int i = 0; i < nt; i++) {
            if (st->as.multi_assign.names && st->as.multi_assign.lens) {
                st->as.multi_assign.names[i] = targets[i]->as.ident.start;
                st->as.multi_assign.lens[i] = targets[i]->as.ident.length;
                targets[i]->as.ident.start = NULL;
            }
            free_expr(targets[i]);
        }
        if (!st->as.multi_assign.names || !st->as.multi_assign.lens) {
            parser->had_error = 1;
            nova_free_stmt(st);
            return NULL;
        }
        if (check(parser, TOK_NEWLINE)) advance_tok(parser);
        return st;
    }

    if (expr->kind == EXPR_VAR && is_assign_op(parser->current.type)) {
        NovaTokenType op = parser->current.type;
        advance_tok(parser);
        NovaExpr* value = parse_expr(parser);
        if (value && !parser->had_error && op == TOK_ASSIGN && check(parser, TOK_ASSIGN)) {
            return parse_chained_assign(parser, expr, value, line);
        }
        if (value && !parser->had_error && op == TOK_ASSIGN) value = parse_tuple_rest(parser, value);
        if (!value || parser->had_error) {
            free_expr(expr);
            free_expr(value);
            return NULL;
        }
        NovaStmt* assign = new_stmt(STMT_ASSIGN, line);
        if (!assign) {
            parser->had_error = 1;
            free_expr(expr);
            free_expr(value);
            return NULL;
        }
        assign->as.assign.name_start = expr->as.ident.start;
        assign->as.assign.name_length = expr->as.ident.length;
        expr->as.ident.start = NULL;
        expr->as.ident.length = 0;

        assign->as.assign.op = op;
        assign->as.assign.value = value;
        free_expr(expr);
        if (check(parser, TOK_NEWLINE)) {
            advance_tok(parser);
        }
        return assign;
    }

    if (expr->kind == EXPR_INDEX && is_assign_op(parser->current.type)) {
        NovaTokenType op = parser->current.type;
        advance_tok(parser);
        NovaExpr* value = parse_expr(parser);
        if (!value || parser->had_error) {
            free_expr(expr);
            free_expr(value);
            return NULL;
        }
        NovaStmt* assign = new_stmt(STMT_INDEX_ASSIGN, line);
        if (!assign) {
            parser->had_error = 1;
            free_expr(expr);
            free_expr(value);
            return NULL;
        }
        assign->as.index_assign.target = expr->as.index.target;
        assign->as.index_assign.index = expr->as.index.index;
        expr->as.index.target = NULL;
        expr->as.index.index = NULL;

        assign->as.index_assign.op = op;
        assign->as.index_assign.value = value;
        free_expr(expr);
        if (check(parser, TOK_NEWLINE)) {
            advance_tok(parser);
        }
        return assign;
    }

    if (expr->kind == EXPR_GET_PROP && is_assign_op(parser->current.type)) {
        NovaTokenType op = parser->current.type;
        advance_tok(parser);
        NovaExpr* value = parse_expr(parser);
        if (!value || parser->had_error) {
            free_expr(expr);
            free_expr(value);
            return NULL;
        }
        NovaStmt* assign = new_stmt(STMT_PROP_ASSIGN, line);
        if (!assign) {
            parser->had_error = 1;
            free_expr(expr);
            free_expr(value);
            return NULL;
        }
        assign->as.prop_assign.target = expr->as.prop.target;
        assign->as.prop_assign.name_start = expr->as.prop.name_start;
        assign->as.prop_assign.name_length = expr->as.prop.name_length;
        expr->as.prop.target = NULL;
        expr->as.prop.name_start = NULL;
        expr->as.prop.name_length = 0;

        assign->as.prop_assign.op = op;
        assign->as.prop_assign.value = value;
        free_expr(expr);
        if (check(parser, TOK_NEWLINE)) {
            advance_tok(parser);
        }
        return assign;
    }

    NovaStmt* stmt = new_stmt(STMT_EXPR, line);
    if (!stmt) {
        parser->had_error = 1;
        free_expr(expr);
        return NULL;
    }
    stmt->as.expr = expr;
    if (check(parser, TOK_NEWLINE)) {
        advance_tok(parser);
    }
    return stmt;
}

/* 다음 토큰 미리 보기 (렉서 상태를 복사해서) */
static NovaTokenType peek_next_type(NovaParser* parser) {
    NovaLexer copy = *parser->lexer;
    return nova_lexer_next(&copy).type;
}

/* const NAME = 값 */
static NovaStmt* parse_const_stmt(NovaParser* parser) {
    int line = parser->current.line;
    advance_tok(parser); /* const */
    consume(parser, TOK_IDENT, "Expected name after 'const'");
    if (parser->had_error) return NULL;
    NovaToken name = parser->previous;
    consume(parser, TOK_ASSIGN, "Expected '=' after const name");
    NovaExpr* value = parser->had_error ? NULL : parse_expr(parser);
    if (value && !parser->had_error) value = parse_tuple_rest(parser, value);
    NovaStmt* st = (value && !parser->had_error) ? new_stmt(STMT_ASSIGN, line) : NULL;
    if (!st) {
        parser->had_error = 1;
        free_expr(value);
        return NULL;
    }
    st->as.assign.name_start = dup_token_str(name.start, name.length);
    st->as.assign.name_length = name.length;
    st->as.assign.op = TOK_ASSIGN;
    st->as.assign.value = value;
    st->as.assign.is_const = 1;
    if (check(parser, TOK_NEWLINE)) advance_tok(parser);
    return st;
}

/* enum Tyre:
       SOFT
       MEDIUM = 5     → Tyre.SOFT == 0, Tyre.MEDIUM == 5, 다음은 6 */
static NovaStmt* parse_enum_stmt(NovaParser* parser) {
    int line = parser->current.line;
    advance_tok(parser); /* enum */
    consume(parser, TOK_IDENT, "Expected enum name");
    if (parser->had_error) return NULL;
    NovaToken name = parser->previous;
    consume(parser, TOK_COLON, "Expected ':' after enum name");
    if (parser->had_error) return NULL;
    while (match_tok(parser, TOK_NEWLINE)) {}
    consume(parser, TOK_INDENT, "Expected indented enum members");
    if (parser->had_error) return NULL;
    NovaStmt* st = new_stmt(STMT_ENUM, line);
    if (!st) {
        parser->had_error = 1;
        return NULL;
    }
    st->as.enum_def.name = dup_token_str(name.start, name.length);
    st->as.enum_def.name_len = name.length;
    while (!parser->had_error && !check(parser, TOK_DEDENT) && !check(parser, TOK_EOF)) {
        if (match_tok(parser, TOK_NEWLINE)) continue;
        consume(parser, TOK_IDENT, "Expected enum member name");
        if (parser->had_error) break;
        NovaToken m = parser->previous;
        NovaExpr* v = NULL;
        if (match_tok(parser, TOK_ASSIGN)) {
            v = parse_expr(parser);
            if (!v || parser->had_error) {
                free_expr(v);
                break;
            }
        }
        int n = st->as.enum_def.count;
        const char** mm = (const char**)realloc((void*)st->as.enum_def.members, sizeof(char*) * (size_t)(n + 1));
        int* ml = mm ? (int*)realloc(st->as.enum_def.member_lens, sizeof(int) * (size_t)(n + 1)) : NULL;
        if (mm) st->as.enum_def.members = mm;
        if (ml) st->as.enum_def.member_lens = ml;
        NovaExpr** mv = ml ? (NovaExpr**)realloc(st->as.enum_def.values, sizeof(NovaExpr*) * (size_t)(n + 1)) : NULL;
        if (!mv) {
            free_expr(v);
            parser->had_error = 1;
            break;
        }
        st->as.enum_def.values = mv;
        st->as.enum_def.members[n] = dup_token_str(m.start, m.length);
        st->as.enum_def.member_lens[n] = m.length;
        st->as.enum_def.values[n] = v;
        st->as.enum_def.count = n + 1;
        if (!check(parser, TOK_DEDENT) && !check(parser, TOK_EOF)) {
            if (!match_tok(parser, TOK_COMMA)) consume(parser, TOK_NEWLINE, "Expected new line after enum member");
        }
    }
    if (!parser->had_error) match_tok(parser, TOK_DEDENT);
    if (parser->had_error) {
        nova_free_stmt(st);
        return NULL;
    }
    return st;
}

/* import "파일.nova" : 그 파일을 한 번만 실행해서 함수 · 값을 쓰게 한다 */
static NovaStmt* parse_import_stmt(NovaParser* parser) {
    int line = parser->current.line;
    advance_tok(parser); /* import */
    consume(parser, TOK_STRING, "Expected a file name string after 'import'");
    if (parser->had_error) return NULL;
    NovaToken t = parser->previous;
    NovaStmt* st = new_stmt(STMT_IMPORT, line);
    if (!st) {
        parser->had_error = 1;
        return NULL;
    }
    st->as.import_stmt.path = dup_token_str(t.start + 1, t.length - 2);
    st->as.import_stmt.path_len = t.length - 2;
    if (check(parser, TOK_NEWLINE)) advance_tok(parser);
    return st;
}

/* throw 값 */
static NovaStmt* parse_throw_stmt(NovaParser* parser, int is_assert) {
    int line = parser->current.line;
    advance_tok(parser);
    NovaStmt* st = new_stmt(is_assert ? STMT_ASSERT : STMT_THROW, line);
    if (!st) {
        parser->had_error = 1;
        return NULL;
    }
    st->as.throw_stmt.value = parse_expr(parser);
    if (!parser->had_error && is_assert && match_tok(parser, TOK_COMMA)) {
        st->as.throw_stmt.message = parse_expr(parser);
    }
    if (parser->had_error || !st->as.throw_stmt.value) {
        nova_free_stmt(st);
        parser->had_error = 1;
        return NULL;
    }
    if (check(parser, TOK_NEWLINE)) advance_tok(parser);
    return st;
}

/* match 값:
       case 1 | 2:      (| 또는 , 로 여러 값)
       case Tyre.SOFT:
       case _:          (나머지 전부) */
static NovaStmt* parse_match_stmt(NovaParser* parser) {
    int line = parser->current.line;
    advance_tok(parser); /* match */
    NovaStmt* st = new_stmt(STMT_MATCH, line);
    if (!st) {
        parser->had_error = 1;
        return NULL;
    }
    st->as.match_stmt.subject = parse_expr(parser);
    if (!parser->had_error) consume(parser, TOK_COLON, "Expected ':' after match value");
    while (!parser->had_error && match_tok(parser, TOK_NEWLINE)) {}
    if (!parser->had_error) consume(parser, TOK_INDENT, "Expected indented 'case' lines");
    while (!parser->had_error && !check(parser, TOK_DEDENT) && !check(parser, TOK_EOF)) {
        if (match_tok(parser, TOK_NEWLINE)) continue;
        if (!token_is_ident_named(&parser->current, "case")) {
            error_at(parser, &parser->current, "Expected 'case' inside match");
            break;
        }
        advance_tok(parser);
        NovaExpr** pats = NULL;
        int np = 0;
        int wildcard = token_is_ident_named(&parser->current, "_") &&
                       (peek_next_type(parser) == TOK_COLON || peek_next_type(parser) == TOK_IF);
        if (wildcard) {
            advance_tok(parser);
        } else {
            do {
                NovaExpr* pe = parse_bitand(parser); /* | 는 패턴 구분이라 그 아래 단계로 */
                if (!pe || parser->had_error) {
                    free_expr(pe);
                    break;
                }
                NovaExpr** np2 = (NovaExpr**)realloc(pats, sizeof(NovaExpr*) * (size_t)(np + 1));
                if (!np2) {
                    free_expr(pe);
                    parser->had_error = 1;
                    break;
                }
                pats = np2;
                pats[np++] = pe;
            } while (match_tok(parser, TOK_PIPE) || match_tok(parser, TOK_COMMA));
        }
        NovaExpr* guard = NULL;
        if (!parser->had_error && match_tok(parser, TOK_IF)) guard = parse_expr(parser); /* case 패턴 if 조건: */
        if (!parser->had_error) consume(parser, TOK_COLON, "Expected ':' after case pattern");
        NovaStmt* body = parser->had_error ? NULL : parse_indented_block(parser);
        int n = st->as.match_stmt.case_count;
        NovaExpr*** pp = body ? (NovaExpr***)realloc(st->as.match_stmt.patterns, sizeof(NovaExpr**) * (size_t)(n + 1)) : NULL;
        if (pp) st->as.match_stmt.patterns = pp;
        int* pc = pp ? (int*)realloc(st->as.match_stmt.pattern_counts, sizeof(int) * (size_t)(n + 1)) : NULL;
        if (pc) st->as.match_stmt.pattern_counts = pc;
        NovaStmt** bb = pc ? (NovaStmt**)realloc(st->as.match_stmt.bodies, sizeof(NovaStmt*) * (size_t)(n + 1)) : NULL;
        if (bb) st->as.match_stmt.bodies = bb;
        NovaExpr** gg = bb ? (NovaExpr**)realloc(st->as.match_stmt.guards, sizeof(NovaExpr*) * (size_t)(n + 1)) : NULL;
        if (!gg) {
            for (int i = 0; i < np; i++) free_expr(pats[i]);
            free(pats);
            free_expr(guard);
            nova_free_stmt(body);
            parser->had_error = 1;
            break;
        }
        st->as.match_stmt.guards = gg;
        st->as.match_stmt.guards[n] = guard;
        st->as.match_stmt.patterns[n] = pats;
        st->as.match_stmt.pattern_counts[n] = np;
        st->as.match_stmt.bodies[n] = body;
        st->as.match_stmt.case_count = n + 1;
    }
    if (!parser->had_error) match_tok(parser, TOK_DEDENT);
    if (parser->had_error) {
        nova_free_stmt(st);
        return NULL;
    }
    return st;
}

static NovaStmt* parse_statement(NovaParser* parser) {
    if (match_tok(parser, TOK_MAKE)) {
        return parse_make_func(parser);
    }
    if (match_tok(parser, TOK_CLASS)) {
        return parse_class_stmt(parser);
    }
    if (match_tok(parser, TOK_TRY)) {
        return parse_try_catch_stmt(parser);
    }
    if (token_is_ident_named(&parser->current, "global")) {
        advance_tok(parser);
        return parse_global_stmt(parser);
    }
    if (token_is_ident_named(&parser->current, "del") && peek_next_type(parser) == TOK_IDENT) {
        int line = parser->current.line;
        advance_tok(parser);
        NovaExpr* target = parse_expr(parser);
        if (!target || parser->had_error) {
            free_expr(target);
            return NULL;
        }
        if (target->kind != EXPR_INDEX) {
            free_expr(target);
            error_at(parser, &parser->previous, "del needs an item like xs[i] or d[key]");
            return NULL;
        }
        NovaStmt* ds = new_stmt(STMT_DEL, line);
        if (!ds) {
            free_expr(target);
            parser->had_error = 1;
            return NULL;
        }
        ds->as.expr = target;
        if (check(parser, TOK_NEWLINE)) advance_tok(parser);
        return ds;
    }
    if (token_is_ident_named(&parser->current, "nonlocal") && peek_next_type(parser) == TOK_IDENT) {
        advance_tok(parser);
        NovaStmt* nl = parse_global_stmt(parser);
        if (nl) nl->as.global_stmt.is_nonlocal = 1;
        return nl;
    }
    if (token_is_ident_named(&parser->current, "const") && peek_next_type(parser) == TOK_IDENT) {
        return parse_const_stmt(parser);
    }
    if (token_is_ident_named(&parser->current, "enum") && peek_next_type(parser) == TOK_IDENT) {
        return parse_enum_stmt(parser);
    }
    if (token_is_ident_named(&parser->current, "import") && peek_next_type(parser) == TOK_STRING) {
        return parse_import_stmt(parser);
    }
    if (token_is_ident_named(&parser->current, "throw") && peek_next_type(parser) != TOK_ASSIGN &&
        peek_next_type(parser) != TOK_LPAREN) {
        return parse_throw_stmt(parser, 0);
    }
    if (token_is_ident_named(&parser->current, "assert") && peek_next_type(parser) != TOK_ASSIGN) {
        return parse_throw_stmt(parser, 1);
    }
    if (token_is_ident_named(&parser->current, "match") && peek_next_type(parser) != TOK_ASSIGN &&
        peek_next_type(parser) != TOK_LPAREN && peek_next_type(parser) != TOK_DOT) {
        return parse_match_stmt(parser);
    }
    if (match_tok(parser, TOK_IF)) {
        return parse_if_stmt(parser);
    }
    if (match_tok(parser, TOK_WHILE)) {
        return parse_while_stmt(parser);
    }
    if (match_tok(parser, TOK_FOR)) {
        return parse_for_stmt(parser);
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
    memset(parser, 0, sizeof(*parser));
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
            if (!parser->had_error) {
                error_at(parser, &parser->previous, "Unexpected dedent");
            }
            continue;
        }
        /* 오류 복구가 토큰을 하나도 못 넘기면 같은 자리에서 영원히 돈다 (예: 줄 맨 앞의 떠도는 catch).
           시작 토큰을 기억해 두고, 복구 뒤에도 그대로면 한 토큰 넘긴다 */
        const char* stmt_start = parser->current.start;
        NovaTokenType stmt_start_type = parser->current.type;
        NovaStmt* stmt = parse_statement(parser);
        if (parser->had_error) {
            parser->had_error_total = 1;
            nova_free_stmt(stmt);
            if (parser->previous.type != TOK_DEDENT) {
                synchronize_stmt(parser);
            }
            if (check(parser, TOK_DEDENT)) advance_tok(parser);
            if (parser->current.start == stmt_start && parser->current.type == stmt_start_type &&
                !check(parser, TOK_EOF)) {
                advance_tok(parser);
            }
            parser->had_error = 0;
            parser->panic_mode = 0;
            continue;
        }
        program_add_stmt(parser, &program, stmt);
    }

    parser->had_error = parser->had_error || parser->had_error_total;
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
        case EXPR_RUNTIME_VALUE:
            printf("<runtime-value>");
            break;
        case EXPR_VAR:
            printf("%.*s", expr->as.ident.length, expr->as.ident.start);
            break;
        case EXPR_DICT:
            printf("{...}");
            break;
        case EXPR_FSTRING:
            printf("f\"...\"");
            break;
        case EXPR_SLICE:
            print_expr(expr->as.slice.target);
            printf("[:]");
            break;
        case EXPR_LISTCOMP:
            printf("[... for ...]");
            break;
        case EXPR_SUPER:
            printf("super()");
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
        case EXPR_GET_PROP:
            print_expr(expr->as.prop.target);
            printf(".%.*s", expr->as.prop.name_length, expr->as.prop.name_start);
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
        case EXPR_CHAINED_CMP:
            printf("(");
            for (int i = 0; i < expr->as.chained_cmp.count; i++) {
                if (i > 0) printf(" op:%d ", (int)expr->as.chained_cmp.ops[i - 1]);
                print_expr(expr->as.chained_cmp.operands[i]);
            }
            printf(")");
            break;
        case EXPR_CALL:
            print_expr(expr->as.call.callee);
            printf("(");
            for (int i = 0; i < expr->as.call.arg_count; i++) {
                if (i > 0) printf(", ");
                if (expr->as.call.arg_names && expr->as.call.arg_names[i]) {
                    printf("%.*s=", expr->as.call.arg_name_lengths[i],
                           expr->as.call.arg_names[i]);
                }
                if (expr->as.call.arg_expansions &&
                    expr->as.call.arg_expansions[i] == NOVA_ARG_SPREAD_POSITIONAL) {
                    printf("*");
                } else if (expr->as.call.arg_expansions &&
                           expr->as.call.arg_expansions[i] == NOVA_ARG_SPREAD_KEYWORD) {
                    printf("**");
                }
                print_expr(expr->as.call.args[i]);
            }
            printf(")");
            break;
        case EXPR_TERNARY:
            printf("(");
            print_expr(expr->as.ternary.then_expr);
            printf(" if ");
            print_expr(expr->as.ternary.cond);
            printf(" else ");
            print_expr(expr->as.ternary.else_expr);
            printf(")");
            break;
        case EXPR_LAMBDA:
            printf("lambda ");
            for (int i = 0; i < expr->as.lambda_expr.param_count; i++) {
                if (i > 0) printf(", ");
                printf("%.*s", expr->as.lambda_expr.param_lengths[i], expr->as.lambda_expr.params[i]);
                if (expr->as.lambda_expr.default_values && expr->as.lambda_expr.default_values[i]) {
                    printf("=");
                    print_expr(expr->as.lambda_expr.default_values[i]);
                }
            }
            if (expr->as.lambda_expr.vararg_name) {
                if (expr->as.lambda_expr.param_count > 0) printf(", ");
                printf("*%.*s", expr->as.lambda_expr.vararg_len, expr->as.lambda_expr.vararg_name);
            }
            if (expr->as.lambda_expr.kwarg_name) {
                if (expr->as.lambda_expr.param_count > 0 || expr->as.lambda_expr.vararg_name) printf(", ");
                printf("**%.*s", expr->as.lambda_expr.kwarg_len, expr->as.lambda_expr.kwarg_name);
            }
            printf(": ");
            print_expr(expr->as.lambda_expr.body_expr);
            break;
    }
}

static void print_stmt(const NovaStmt* stmt, int indent) {
    if (!stmt) return;
    print_indent(indent);
    switch (stmt->kind) {
        case STMT_MULTI_ASSIGN:
        case STMT_ENUM:
        case STMT_IMPORT:
        case STMT_MATCH:
        case STMT_THROW:
        case STMT_ASSERT:
            printf("(stmt)\n");
            break;
        case STMT_EXPR:
            print_expr(stmt->as.expr);
            printf("\n");
            break;
        case STMT_DEL:
            printf("del ");
            print_expr(stmt->as.expr);
            printf("\n");
            break;
        case STMT_ASSIGN:
            printf("%.*s %s ", stmt->as.assign.name_length, stmt->as.assign.name_start,
                   assign_op_str(stmt->as.assign.op));
            print_expr(stmt->as.assign.value);
            printf("\n");
            break;
        case STMT_INDEX_ASSIGN:
            print_expr(stmt->as.index_assign.target);
            printf("[");
            print_expr(stmt->as.index_assign.index);
            printf("] %s ", assign_op_str(stmt->as.index_assign.op));
            print_expr(stmt->as.index_assign.value);
            printf("\n");
            break;
        case STMT_PROP_ASSIGN:
            print_expr(stmt->as.prop_assign.target);
            printf(".%.*s %s ", stmt->as.prop_assign.name_length, stmt->as.prop_assign.name_start,
                   assign_op_str(stmt->as.prop_assign.op));
            print_expr(stmt->as.prop_assign.value);
            printf("\n");
            break;
        case STMT_GLOBAL:
            printf("global ");
            for (int i = 0; i < stmt->as.global_stmt.count; i++) {
                if (i > 0) printf(", ");
                printf("%.*s", stmt->as.global_stmt.name_lengths[i], stmt->as.global_stmt.names[i]);
            }
            printf("\n");
            break;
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
        case STMT_FOR:
            printf("for %.*s in ", stmt->as.for_stmt.var_length, stmt->as.for_stmt.var_start);
            print_expr(stmt->as.for_stmt.iterable);
            printf(":\n");
            print_stmt(stmt->as.for_stmt.body, indent + 2);
            break;
        case STMT_FOR_RANGE:
            printf("for %.*s in ", stmt->as.for_range.var_length, stmt->as.for_range.var_start);
            print_expr(stmt->as.for_range.start_expr);
            printf(" to ");
            print_expr(stmt->as.for_range.end_expr);
            printf(":\n");
            print_stmt(stmt->as.for_range.body, indent + 2);
            break;
        case STMT_FUNC_DEF:
            printf("make %.*s(", stmt->as.func_def.name_length, stmt->as.func_def.name_start);
            for (int i = 0; i < stmt->as.func_def.param_count; i++) {
                if (i > 0) printf(", ");
                printf("%.*s", stmt->as.func_def.param_lengths[i], stmt->as.func_def.params[i]);
                if (stmt->as.func_def.default_values && stmt->as.func_def.default_values[i]) {
                    printf("=");
                    print_expr(stmt->as.func_def.default_values[i]);
                }
            }
            if (stmt->as.func_def.vararg_name) {
                if (stmt->as.func_def.param_count > 0) printf(", ");
                printf("*%.*s", stmt->as.func_def.vararg_len, stmt->as.func_def.vararg_name);
            }
            if (stmt->as.func_def.kwarg_name) {
                if (stmt->as.func_def.param_count > 0 || stmt->as.func_def.vararg_name) printf(", ");
                printf("**%.*s", stmt->as.func_def.kwarg_len, stmt->as.func_def.kwarg_name);
            }
            printf("):\n");
            print_stmt(stmt->as.func_def.body, indent + 2);
            break;
        case STMT_CLASS_DEF:
            printf("class %.*s:\n", stmt->as.class_def.name_length, stmt->as.class_def.name_start);
            for (int i = 0; i < stmt->as.class_def.var_count; i++) print_stmt(stmt->as.class_def.vars[i], indent + 2);
            for (int i = 0; i < stmt->as.class_def.method_count; i++) {
                print_stmt(stmt->as.class_def.methods[i], indent + 2);
            }
            break;
        case STMT_TRY_CATCH:
            printf("try:\n");
            print_stmt(stmt->as.try_catch.try_block, indent + 2);
            print_indent(indent);
            if (stmt->as.try_catch.catch_block) {
                printf("catch");
                if (stmt->as.try_catch.err_var_start) {
                    printf(" %.*s", stmt->as.try_catch.err_var_length, stmt->as.try_catch.err_var_start);
                }
                printf(":\n");
                print_stmt(stmt->as.try_catch.catch_block, indent + 2);
            }
            if (stmt->as.try_catch.finally_block) {
                if (stmt->as.try_catch.catch_block) print_indent(indent);
                printf("finally:\n");
                print_stmt(stmt->as.try_catch.finally_block, indent + 2);
            }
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

void nova_retain_expr(NovaExpr* expr) {
    if (expr) NOVA_RC_INC(&expr->ref_count);
}

void nova_free_expr(NovaExpr* expr) {
    free_expr(expr);
}

static void free_expr(NovaExpr* expr) {
    if (!expr) return;
    if (NOVA_RC_DEC(&expr->ref_count) > 0) {
        return; /* 아직 lambda 값이 들고 있음 */
    }
    switch (expr->kind) {
        case EXPR_LITERAL_STRING:
            free((void*)expr->as.string_val.start);
            expr->as.string_val.start = NULL;
            expr->as.string_val.length = 0;
            break;
        case EXPR_VAR:
            free((void*)expr->as.ident.start);
            expr->as.ident.start = NULL;
            expr->as.ident.length = 0;
            break;
        case EXPR_FSTRING:
            for (int i = 0; i < expr->as.fstring.count; i++) {
                free_expr(expr->as.fstring.parts[i]);
                free(expr->as.fstring.specs[i]);
            }
            free(expr->as.fstring.parts);
            free(expr->as.fstring.specs);
            break;
        case EXPR_SLICE:
            free_expr(expr->as.slice.target);
            free_expr(expr->as.slice.start);
            free_expr(expr->as.slice.end);
            free_expr(expr->as.slice.step);
            break;
        case EXPR_SUPER:
            free((void*)expr->as.super_ref.class_name);
            free((void*)expr->as.super_ref.self_name);
            break;
        case EXPR_LISTCOMP:
            free_expr(expr->as.listcomp.key);
            free_expr(expr->as.listcomp.elem);
            free_expr(expr->as.listcomp.iter);
            free_expr(expr->as.listcomp.cond);
            for (int i = 0; i < expr->as.listcomp.var_count; i++) free((void*)expr->as.listcomp.vars[i]);
            free(expr->as.listcomp.vars);
            free(expr->as.listcomp.var_lens);
            break;
        case EXPR_RUNTIME_VALUE:
            break;
        case EXPR_LIST:
        case EXPR_DICT:
            for (int i = 0; i < expr->as.list_literal.count; i++) {
                free_expr(expr->as.list_literal.items[i]);
            }
            free(expr->as.list_literal.items);
            expr->as.list_literal.items = NULL;
            expr->as.list_literal.count = 0;
            expr->as.list_literal.capacity = 0;
            break;
        case EXPR_INDEX:
            free_expr(expr->as.index.target);
            free_expr(expr->as.index.index);
            break;
        case EXPR_GET_PROP:
            free_expr(expr->as.prop.target);
            free((void*)expr->as.prop.name_start);
            expr->as.prop.name_start = NULL;
            expr->as.prop.name_length = 0;
            break;
        case EXPR_UNARY:
            free_expr(expr->as.unary.right);
            break;
        case EXPR_BINARY:
            free_expr(expr->as.binary.left);
            free_expr(expr->as.binary.right);
            break;
        case EXPR_CHAINED_CMP:
            for (int i = 0; i < expr->as.chained_cmp.count; i++) {
                free_expr(expr->as.chained_cmp.operands[i]);
            }
            free(expr->as.chained_cmp.operands);
            free(expr->as.chained_cmp.ops);
            expr->as.chained_cmp.operands = NULL;
            expr->as.chained_cmp.ops = NULL;
            expr->as.chained_cmp.count = 0;
            break;
        case EXPR_CALL:
            free_expr(expr->as.call.callee);
            for (int i = 0; i < expr->as.call.arg_count; i++) {
                free_expr(expr->as.call.args[i]);
                if (expr->as.call.arg_names) {
                    free((void*)expr->as.call.arg_names[i]);
                }
            }
            free(expr->as.call.args);
            free((void*)expr->as.call.arg_names);
            free(expr->as.call.arg_name_lengths);
            free(expr->as.call.arg_expansions);
            expr->as.call.args = NULL;
            expr->as.call.arg_names = NULL;
            expr->as.call.arg_name_lengths = NULL;
            expr->as.call.arg_expansions = NULL;
            expr->as.call.arg_count = 0;
            expr->as.call.arg_capacity = 0;
            break;
        case EXPR_TERNARY:
            free_expr(expr->as.ternary.cond);
            free_expr(expr->as.ternary.then_expr);
            free_expr(expr->as.ternary.else_expr);
            break;
        case EXPR_LAMBDA:
            for (int i = 0; i < expr->as.lambda_expr.param_count; i++) {
                free((void*)expr->as.lambda_expr.params[i]);
                if (expr->as.lambda_expr.default_values) {
                    free_expr(expr->as.lambda_expr.default_values[i]);
                }
            }
            free(expr->as.lambda_expr.params);
            free(expr->as.lambda_expr.param_lengths);
            free(expr->as.lambda_expr.default_values);
            free((void*)expr->as.lambda_expr.vararg_name);
            free((void*)expr->as.lambda_expr.kwarg_name);
            free_expr(expr->as.lambda_expr.body_expr);
            break;
        default:
            break;
    }
    free(expr);
}

void nova_free_stmt(NovaStmt* stmt) {
    if (!stmt) return;
    if (NOVA_RC_DEC(&stmt->ref_count) > 0) {
        return;
    }
    switch (stmt->kind) {
        case STMT_EXPR:
        case STMT_DEL:
            free_expr(stmt->as.expr);
            break;
        case STMT_ASSIGN:
            free((void*)stmt->as.assign.name_start);
            stmt->as.assign.name_start = NULL;
            stmt->as.assign.name_length = 0;
            free_expr(stmt->as.assign.value);
            break;
        case STMT_INDEX_ASSIGN:
            free_expr(stmt->as.index_assign.target);
            free_expr(stmt->as.index_assign.index);
            free_expr(stmt->as.index_assign.value);
            break;
        case STMT_PROP_ASSIGN:
            free_expr(stmt->as.prop_assign.target);
            free((void*)stmt->as.prop_assign.name_start);
            stmt->as.prop_assign.name_start = NULL;
            stmt->as.prop_assign.name_length = 0;
            free_expr(stmt->as.prop_assign.value);
            break;
        case STMT_GLOBAL:
            for (int i = 0; i < stmt->as.global_stmt.count; i++) {
                free((void*)stmt->as.global_stmt.names[i]);
            }
            free((void*)stmt->as.global_stmt.names);
            free(stmt->as.global_stmt.name_lengths);
            stmt->as.global_stmt.names = NULL;
            stmt->as.global_stmt.name_lengths = NULL;
            stmt->as.global_stmt.count = 0;
            stmt->as.global_stmt.capacity = 0;
            break;
        case STMT_RETURN:
            free_expr(stmt->as.return_value);
            break;
        case STMT_IF: {
            /* elif 사슬은 반복으로 푼다 (재귀하면 elif 수만큼 C 스택을 쓴다).
               다음 elif 를 다른 곳이 아직 붙잡고 있으면 거기서 멈춘다 */
            NovaStmt* next = stmt->as.if_stmt.else_branch;
            free_expr(stmt->as.if_stmt.condition);
            nova_free_stmt(stmt->as.if_stmt.then_branch);
            while (next && next->kind == STMT_IF) {
                if (NOVA_RC_DEC(&next->ref_count) > 0) {
                    next = NULL;
                    break;
                }
                NovaStmt* after = next->as.if_stmt.else_branch;
                free_expr(next->as.if_stmt.condition);
                nova_free_stmt(next->as.if_stmt.then_branch);
                free(next);
                next = after;
            }
            nova_free_stmt(next);
            break;
        }
        case STMT_WHILE:
            nova_vm_chunk_free(stmt->as.while_stmt.vm_chunk);
            free_expr(stmt->as.while_stmt.condition);
            nova_free_stmt(stmt->as.while_stmt.body);
            break;
        case STMT_FOR:
            free((void*)stmt->as.for_stmt.var_start);
            stmt->as.for_stmt.var_start = NULL;
            stmt->as.for_stmt.var_length = 0;
            nova_vm_chunk_free(stmt->as.for_stmt.vm_chunk);
            free_expr(stmt->as.for_stmt.iterable);
            nova_free_stmt(stmt->as.for_stmt.body);
            for (int i = 0; i < stmt->as.for_stmt.more_count; i++) free((void*)stmt->as.for_stmt.more_vars[i]);
            free((void*)stmt->as.for_stmt.more_vars);
            free(stmt->as.for_stmt.more_lens);
            break;
        case STMT_ENUM:
            free((void*)stmt->as.enum_def.name);
            for (int i = 0; i < stmt->as.enum_def.count; i++) {
                free((void*)stmt->as.enum_def.members[i]);
                free_expr(stmt->as.enum_def.values[i]);
            }
            free((void*)stmt->as.enum_def.members);
            free(stmt->as.enum_def.member_lens);
            free(stmt->as.enum_def.values);
            break;
        case STMT_IMPORT:
            free(stmt->as.import_stmt.path);
            break;
        case STMT_THROW:
        case STMT_ASSERT:
            free_expr(stmt->as.throw_stmt.value);
            free_expr(stmt->as.throw_stmt.message);
            break;
        case STMT_MATCH:
            free_expr(stmt->as.match_stmt.subject);
            for (int i = 0; i < stmt->as.match_stmt.case_count; i++) {
                for (int k = 0; k < stmt->as.match_stmt.pattern_counts[i]; k++) free_expr(stmt->as.match_stmt.patterns[i][k]);
                free(stmt->as.match_stmt.patterns[i]);
                free_expr(stmt->as.match_stmt.guards[i]);
                nova_free_stmt(stmt->as.match_stmt.bodies[i]);
            }
            free(stmt->as.match_stmt.patterns);
            free(stmt->as.match_stmt.pattern_counts);
            free(stmt->as.match_stmt.bodies);
            free(stmt->as.match_stmt.guards);
            break;
        case STMT_MULTI_ASSIGN:
            for (int i = 0; i < stmt->as.multi_assign.count; i++) {
                if (stmt->as.multi_assign.names) free((void*)stmt->as.multi_assign.names[i]);
            }
            free((void*)stmt->as.multi_assign.names);
            free(stmt->as.multi_assign.lens);
            free_expr(stmt->as.multi_assign.value);
            break;
        case STMT_FOR_RANGE:
            free((void*)stmt->as.for_range.var_start);
            stmt->as.for_range.var_start = NULL;
            stmt->as.for_range.var_length = 0;
            free_expr(stmt->as.for_range.start_expr);
            free_expr(stmt->as.for_range.end_expr);
            nova_free_stmt(stmt->as.for_range.body);
            break;
        case STMT_FUNC_DEF:
            free((void*)stmt->as.func_def.name_start);
            stmt->as.func_def.name_length = 0;
            for (int i = 0; i < stmt->as.func_def.param_count; i++) {
                free((void*)stmt->as.func_def.params[i]);
                if (stmt->as.func_def.default_values) {
                    free_expr(stmt->as.func_def.default_values[i]);
                }
            }
            free(stmt->as.func_def.params);
            free(stmt->as.func_def.param_lengths);
            free(stmt->as.func_def.default_values);
            free((void*)stmt->as.func_def.vararg_name);
            free((void*)stmt->as.func_def.kwarg_name);
            nova_vm_chunk_free(stmt->as.func_def.vm_chunk);
            stmt->as.func_def.vm_chunk = NULL;
            nova_free_stmt(stmt->as.func_def.body);
            break;
        case STMT_CLASS_DEF:
            free((void*)stmt->as.class_def.name_start);
            for (int i = 0; i < stmt->as.class_def.method_count; i++) {
                nova_free_stmt(stmt->as.class_def.methods[i]);
            }
            free(stmt->as.class_def.methods);
            for (int i = 0; i < stmt->as.class_def.var_count; i++) nova_free_stmt(stmt->as.class_def.vars[i]);
            free(stmt->as.class_def.vars);
            free_expr(stmt->as.class_def.base);
            break;
        case STMT_TRY_CATCH:
            nova_free_stmt(stmt->as.try_catch.try_block);
            free((void*)stmt->as.try_catch.err_var_start);
            stmt->as.try_catch.err_var_start = NULL;
            stmt->as.try_catch.err_var_length = 0;
            nova_free_stmt(stmt->as.try_catch.catch_block);
            nova_free_stmt(stmt->as.try_catch.finally_block);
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