#ifndef NOVA_PARSER_H
#define NOVA_PARSER_H

#include "lexer.h"

typedef enum {
    EXPR_LITERAL_NUMBER,
    EXPR_LITERAL_STRING,
    EXPR_LITERAL_BOOL,
    EXPR_LITERAL_NONE,
    EXPR_VAR,
    EXPR_UNARY,
    EXPR_BINARY,
    EXPR_CALL
} NovaExprKind;

typedef struct NovaExpr NovaExpr;
typedef struct NovaStmt NovaStmt;

struct NovaExpr {
    NovaExprKind kind;
    int line;
    union {
        double number_val;
        struct {
            const char* start;
            int length;
        } string_val;
        int bool_val;
        struct {
            const char* start;
            int length;
        } ident;
        struct {
            NovaTokenType op;
            NovaExpr* right;
        } unary;
        struct {
            NovaTokenType op;
            NovaExpr* left;
            NovaExpr* right;
        } binary;
        struct {
            NovaExpr* callee;
            NovaExpr** args;
            int arg_count;
            int arg_capacity;
        } call;
    } as;
};

typedef enum {
    STMT_EXPR,
    STMT_ASSIGN,
    STMT_RETURN,
    STMT_PASS,
    STMT_IF,
    STMT_WHILE,
    STMT_FUNC_DEF,
    STMT_BLOCK
} NovaStmtKind;

struct NovaStmt {
    NovaStmtKind kind;
    int line;
    union {
        NovaExpr* expr;
        struct {
            const char* name_start;
            int name_length;
            NovaTokenType op; /* TOK_ASSIGN, TOK_PLUS_EQ, TOK_MINUS_EQ */
            NovaExpr* value;
        } assign;
        NovaExpr* return_value;
        struct {
            NovaExpr* condition;
            NovaStmt* then_branch;
            NovaStmt* else_branch; /* STMT_BLOCK 또는 다음 STMT_IF */
        } if_stmt;
        struct {
            NovaExpr* condition;
            NovaStmt* body; /* STMT_BLOCK */
        } while_stmt;
        struct {
            const char* name_start;
            int name_length;
            const char** params;
            int* param_lengths;
            int param_count;
            NovaStmt* body; /* STMT_BLOCK */
        } func_def;
        struct {
            NovaStmt** items;
            int count;
            int capacity;
        } block;
    } as;
};

typedef struct {
    NovaStmt** statements;
    int count;
    int capacity;
} NovaProgram;

typedef struct {
    NovaLexer* lexer;
    NovaToken current;
    NovaToken previous;
    int had_error;
} NovaParser;

void nova_parser_init(NovaParser* parser, NovaLexer* lexer);
NovaProgram nova_parse_program(NovaParser* parser);
void nova_free_program(NovaProgram* program);
void nova_print_program(const NovaProgram* program, int indent);

#endif