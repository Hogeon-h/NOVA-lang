#ifndef NOVA_EVAL_H
#define NOVA_EVAL_H

#include "parser.h"

typedef enum {
    VAL_NONE = 0,
    VAL_BOOL,
    VAL_NUMBER,
    VAL_STRING,
    VAL_LIST,
    VAL_FUNC,
    VAL_NATIVE_FUNC
} NovaValueKind;

typedef struct NovaEnv NovaEnv;
typedef struct NovaEvaluator NovaEvaluator;
typedef struct NovaValue NovaValue;
typedef struct NovaList NovaList;

typedef NovaValue (*NovaNativeFn)(NovaEvaluator* eval, int argc, const NovaValue* argv, void* user_data);

struct NovaList {
    NovaValue* items;
    int count;
    int capacity;
    int ref_count;
};

struct NovaValue {
    NovaValueKind kind;
    union {
        int bool_val;
        double number_val;
        struct {
            char* chars;
            int length;
        } string_val;
        NovaList* list_val;
        struct {
            const NovaStmt* decl; /* STMT_FUNC_DEF */
            NovaEnv* closure;
        } func_val;
        NovaNativeFn native_fn;
    } as;
};

struct NovaEnv {
    NovaEnv* parent;
    int ref_count;
    char** names;
    NovaValue* values;
    int count;
    int capacity;
};

struct NovaEvaluator {
    NovaEnv* globals;
    void* user_data;
    int had_error;
};

void nova_evaluator_init(NovaEvaluator* eval);
void nova_evaluator_free(NovaEvaluator* eval);
NovaValue nova_eval_program(NovaEvaluator* eval, const NovaProgram* program);
NovaValue nova_call_value(NovaEvaluator* eval, NovaValue callee, int argc, const NovaValue* argv, int line);
void nova_print_value(NovaValue val);
void nova_free_value(NovaValue* val);

#endif