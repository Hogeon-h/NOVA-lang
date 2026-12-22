#ifndef NOVA_PARSER_H
#define NOVA_PARSER_H

#include "lexer.h"

typedef enum {
    EXPR_LITERAL_NUMBER,
    EXPR_LITERAL_STRING,
    EXPR_LITERAL_BOOL,
    EXPR_LITERAL_NONE,
    EXPR_VAR,
    EXPR_LIST,
    EXPR_INDEX,
    EXPR_GET_PROP,
    EXPR_UNARY,
    EXPR_BINARY,
    EXPR_CHAINED_CMP,
    EXPR_CALL,
    EXPR_TERNARY,
    EXPR_LAMBDA,
    EXPR_DICT, /* list_literal.items 에 키, 값, 키, 값 … */
    EXPR_FSTRING,
    EXPR_SLICE,
    EXPR_LISTCOMP,
    EXPR_SUPER, /* super(): string_val 에 클래스 이름, ident 는 못 쓰니 lambda_expr 재사용 안 함 */
    EXPR_RUNTIME_VALUE /* evaluator-created temporary call argument; parser AST does not own it */
} NovaExprKind;

typedef struct NovaExpr NovaExpr;
typedef struct NovaStmt NovaStmt;

typedef enum {
    NOVA_ARG_NORMAL = 0,
    NOVA_ARG_SPREAD_POSITIONAL,
    NOVA_ARG_SPREAD_KEYWORD
} NovaArgExpansion;

struct NovaExpr {
    NovaExprKind kind;
    int line;
    int ref_count; /* lambda 값이 AST 노드를 붙잡을 수 있어서 (make 함수의 NovaStmt 와 같은 방식) */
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
            /* 실행하면서 채우는 기억(힌트): 이 이름을 지난번에 env 사슬의 몇 번째(cache_depth) env 의
               몇 번 칸(cache_slot)에서 찾았는지. 쓸 때마다 이름이 맞는지 확인하므로 틀려도 느려질 뿐이다 */
            int cache_depth;
            int cache_slot;
            int builtin_hint; /* 호출 대상 이름이 eval_call 의 내장 함수인지: 0 = 아직 모름, 1 = 내장, 2 = 아님 */
        } ident;
        struct {
            NovaExpr** items;
            int count;
            int capacity;
        } list_literal;
        struct {
            NovaExpr* target;
            NovaExpr* index;
        } index;
        struct {
            NovaExpr* target;
            const char* name_start;
            int name_length;
            int prop_hint; /* 실행 중 기억: 지난번 찾은 속성 칸 번호 + 1 (0 = 모름). 이름을 확인하고 쓰므로 틀려도 느려질 뿐 */
            int method_hint; /* 실행 중 기억: 값 종류 * 64 + 내장 메서드 번호 (0 = 모름) */
        } prop;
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
            NovaExpr** operands; /* count items */
            NovaTokenType* ops;  /* count - 1 items (TOK_NOT means 'not in') */
            int count;
        } chained_cmp;
        struct {
            NovaExpr* callee;
            NovaExpr** args;
            const char** arg_names;
            int* arg_name_lengths;
            unsigned char* arg_expansions;
            int arg_count;
            int arg_capacity;
        } call;
        struct {
            NovaExpr* cond;
            NovaExpr* then_expr;
            NovaExpr* else_expr;
        } ternary;
        struct {
            const char** params;
            int* param_lengths;
            NovaExpr** default_values;
            int param_count;
            const char* vararg_name;
            int vararg_len;
            const char* kwarg_name;
            int kwarg_len;
            NovaExpr* body_expr;
        } lambda_expr;
        struct {
            NovaExpr** parts; /* 글자 부분은 EXPR_LITERAL_STRING */
            char** specs;     /* {x:.1f} 의 ".1f" (없으면 NULL) */
            int count;
        } fstring;
        struct {
            NovaExpr* target;
            NovaExpr* start; /* 없으면 NULL */
            NovaExpr* end;
            NovaExpr* step;
        } slice;
        struct {
            const char* class_name;
            int class_len;
            const char* self_name;
            int self_len;
        } super_ref;
        struct {
            NovaExpr* elem;     /* [elem for var in iter if cond] */
            const char** vars;  /* for a, b in ... 처럼 여러 개 가능 */
            int* var_lens;
            int var_count;
            NovaExpr* iter;
            NovaExpr* cond;     /* 없으면 NULL */
            NovaExpr* key;      /* dict 내포 {key: elem for ...} 의 키 (리스트 내포는 NULL) */
        } listcomp;
        struct NovaValue* runtime_value;
    } as;
};

typedef enum {
    STMT_EXPR = 100, /* EXPR_* 와 겹치지 않게: 함수 값의 decl 이 문장(make)인지 식(lambda)인지 kind 로 구분한다 */
    STMT_ASSIGN,
    STMT_INDEX_ASSIGN,
    STMT_PROP_ASSIGN,
    STMT_RETURN,
    STMT_BREAK,
    STMT_CONTINUE,
    STMT_PASS,
    STMT_GLOBAL,
    STMT_IF,
    STMT_WHILE,
    STMT_FOR,
    STMT_FOR_RANGE,
    STMT_FUNC_DEF,
    STMT_CLASS_DEF,
    STMT_TRY_CATCH,
    STMT_BLOCK,
    STMT_MULTI_ASSIGN,
    STMT_ENUM,
    STMT_IMPORT,
    STMT_MATCH,
    STMT_THROW,
    STMT_ASSERT,
    STMT_DEL /* del xs[i] · del d[k]: as.expr 에 EXPR_INDEX */
} NovaStmtKind;

struct NovaStmt {
    NovaStmtKind kind;
    int line;
    int ref_count;
    union {
        NovaExpr* expr;
        struct {
            const char* name_start;
            int name_length;
            NovaTokenType op; /* TOK_ASSIGN, TOK_PLUS_EQ, TOK_MINUS_EQ, TOK_STAR_EQ, TOK_SLASH_EQ, TOK_DSLASH_EQ, TOK_PERCENT_EQ */
            NovaExpr* value;
            int is_const;     /* const NAME = ... */
            int slot_hint;    /* 실행 중 기억: 지난번에 넣은 env 칸 번호 + 1 (0 = 모름). 이름을 확인하고 쓰므로 틀려도 느려질 뿐 */
        } assign;
        struct {
            const char* name;
            int name_len;
            const char** members;
            int* member_lens;
            NovaExpr** values; /* 없으면 NULL (앞 값 + 1, 처음은 0) */
            int count;
        } enum_def;
        struct {
            char* path;
            int path_len;
        } import_stmt;
        struct {
            const char** names; /* a, b = ... */
            int* lens;
            int count;
            NovaExpr* value;
        } multi_assign;
        struct {
            NovaExpr* target;
            NovaExpr* index;
            NovaTokenType op; /* TOK_ASSIGN, TOK_PLUS_EQ, TOK_MINUS_EQ, TOK_STAR_EQ, TOK_SLASH_EQ, TOK_DSLASH_EQ, TOK_PERCENT_EQ */
            NovaExpr* value;
        } index_assign;
        struct {
            NovaExpr* target;
            const char* name_start;
            int name_length;
            NovaTokenType op; /* TOK_ASSIGN, TOK_PLUS_EQ, TOK_MINUS_EQ, TOK_STAR_EQ, TOK_SLASH_EQ, TOK_DSLASH_EQ, TOK_PERCENT_EQ */
            NovaExpr* value;
            int prop_hint;    /* 위 prop.prop_hint 와 같은 기억 */
        } prop_assign;
        struct {
            const char** names;
            int* name_lengths;
            int count;
            int capacity;
            int is_nonlocal; /* nonlocal a, b (global 과 같은 모양) */
        } global_stmt;
        NovaExpr* return_value;
        struct {
            NovaExpr* condition;
            NovaStmt* then_branch;
            NovaStmt* else_branch; /* STMT_BLOCK 또는 다음 STMT_IF */
        } if_stmt;
        struct {
            NovaExpr* condition;
            NovaStmt* body; /* STMT_BLOCK */
            void* vm_chunk; /* 함수 밖에서 돌 때 만든 바이트코드 (eval.c 의 vm). NULL = 아직, 1 = 못 만듦 */
        } while_stmt;
        struct {
            const char* var_start;
            int var_length;
            NovaExpr* iterable;
            NovaStmt* body; /* STMT_BLOCK */
            const char** more_vars; /* for a, b in ...: var_start 가 a, 나머지가 여기 */
            int* more_lens;
            int more_count;
            int slot_hint;    /* 반복 변수 칸 기억 (assign.slot_hint 와 같은 방식) */
            void* vm_chunk;   /* while_stmt.vm_chunk 와 같음 */
        } for_stmt;
        struct {
            const char* var_start;
            int var_length;
            NovaExpr* start_expr;
            NovaExpr* end_expr;
            int inclusive;
            NovaStmt* body; /* STMT_BLOCK */
            int slot_hint;    /* 반복 변수 칸 기억 (assign.slot_hint 와 같은 방식) */
        } for_range;
        struct {
            const char* name_start;
            int name_length;
            const char** params;
            int* param_lengths;
            NovaExpr** default_values;
            int param_count;
            const char* vararg_name;
            int vararg_len;
            const char* kwarg_name;
            int kwarg_len;
            NovaStmt* body; /* STMT_BLOCK */
            void* vm_chunk;  /* 처음 부를 때 만든 바이트코드 (eval.c 의 vm). NULL = 아직, 1 = 못 만듦 */
        } func_def;
        struct {
            const char* name_start;
            int name_length;
            NovaStmt** methods;
            int method_count;
            NovaExpr* base; /* class B(A): 의 A (없으면 NULL) */
            NovaStmt** vars; /* 클래스 변수: 몸체의 이름 = 값 (STMT_ASSIGN) */
            int var_count;
        } class_def;
        struct {
            NovaExpr* subject;
            NovaExpr*** patterns; /* case 마다 패턴 목록 (case _ 는 0 개) */
            int* pattern_counts;
            NovaStmt** bodies;
            NovaExpr** guards;    /* case 패턴 if 조건: (없으면 NULL) */
            int case_count;
        } match_stmt;
        struct {
            NovaExpr* value;   /* throw 값 · assert 조건 */
            NovaExpr* message; /* assert 메시지 (없으면 NULL) */
        } throw_stmt;
        struct {
            NovaStmt* try_block;
            const char* err_var_start;
            int err_var_length;
            NovaStmt* catch_block;   /* catch 가 없으면 NULL (그때는 finally_block 이 있다) */
            NovaStmt* finally_block; /* 없으면 NULL */
        } try_catch;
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
    int had_error_total;
    int panic_mode;
    /* super() 용: 지금 파싱 중인 클래스 이름 · 메서드의 첫 매개변수(self) 이름 */
    const char* cur_class;
    int cur_class_len;
    const char* cur_self;
    int cur_self_len;
    int next_is_method;
    /* 식이 얼마나 깊게 겹쳤는지 (괄호 · 단항 · 이어진 연산). 너무 깊으면 스택이 넘치기 전에 파싱 오류로 막는다 */
    int expr_depth;
} NovaParser;

void nova_parser_init(NovaParser* parser, NovaLexer* lexer);
NovaProgram nova_parse_program(NovaParser* parser);
void nova_free_stmt(NovaStmt* stmt);
void nova_retain_expr(NovaExpr* expr);
void nova_free_expr(NovaExpr* expr);
void nova_free_program(NovaProgram* program);
void nova_print_program(const NovaProgram* program, int indent);

/* eval.c 의 바이트코드 해제 (함수 선언을 지울 때) */
void nova_vm_chunk_free(void* chunk);

#endif