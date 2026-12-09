#include "eval.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum {
    FLOW_NORMAL = 0,
    FLOW_RETURN
} NovaFlowKind;

typedef struct {
    NovaFlowKind flow;
    NovaValue value;
} NovaExecResult;

static NovaValue val_none(void) {
    NovaValue v;
    memset(&v, 0, sizeof(v));
    v.kind = VAL_NONE;
    return v;
}

static NovaValue val_bool(int b) {
    NovaValue v;
    memset(&v, 0, sizeof(v));
    v.kind = VAL_BOOL;
    v.as.bool_val = b ? 1 : 0;
    return v;
}

static NovaValue val_number(double n) {
    NovaValue v;
    memset(&v, 0, sizeof(v));
    v.kind = VAL_NUMBER;
    v.as.number_val = n;
    return v;
}

static NovaValue val_string_n(const char* src, int len) {
    NovaValue v;
    memset(&v, 0, sizeof(v));
    v.kind = VAL_STRING;
    v.as.string_val.length = len;
    v.as.string_val.chars = (char*)malloc((size_t)len + 1);
    if (!v.as.string_val.chars) {
        v.kind = VAL_NONE;
        v.as.string_val.length = 0;
        return v;
    }
    if (len > 0 && src != NULL) {
        memcpy(v.as.string_val.chars, src, (size_t)len);
    }
    v.as.string_val.chars[len] = '\0';
    return v;
}

static NovaValue val_func(const NovaStmt* decl, NovaEnv* closure) {
    NovaValue v;
    memset(&v, 0, sizeof(v));
    v.kind = VAL_FUNC;
    v.as.func_val.decl = decl;
    v.as.func_val.closure = closure;
    return v;
}

static NovaValue clone_value(NovaValue src) {
    if (src.kind == VAL_STRING) {
        return val_string_n(src.as.string_val.chars, src.as.string_val.length);
    }
    return src;
}

void nova_free_value(NovaValue* val) {
    if (!val) return;
    if (val->kind == VAL_STRING) {
        free(val->as.string_val.chars);
        val->as.string_val.chars = NULL;
        val->as.string_val.length = 0;
    }
    val->kind = VAL_NONE;
}

static int is_truthy(NovaValue v) {
    switch (v.kind) {
        case VAL_NONE:
            return 0;
        case VAL_BOOL:
            return v.as.bool_val != 0;
        case VAL_NUMBER:
            return v.as.number_val != 0.0;
        case VAL_STRING:
            return v.as.string_val.length > 0;
        case VAL_FUNC:
        case VAL_NATIVE_FUNC:
            return 1;
        default:
            return 0;
    }
}

void nova_print_value(NovaValue val) {
    switch (val.kind) {
        case VAL_NONE:
            printf("None");
            break;
        case VAL_BOOL:
            printf("%s", val.as.bool_val ? "True" : "False");
            break;
        case VAL_NUMBER:
            if (fabs(val.as.number_val - trunc(val.as.number_val)) < 1e-12) {
                printf("%.0f", val.as.number_val);
            } else {
                printf("%g", val.as.number_val);
            }
            break;
        case VAL_STRING:
            printf("%.*s", val.as.string_val.length, val.as.string_val.chars);
            break;
        case VAL_FUNC:
        case VAL_NATIVE_FUNC:
            printf("<function>");
            break;
    }
}

/* --- Environment (Scope) --- */

static NovaEnv* env_new(NovaEnv* parent) {
    NovaEnv* env = (NovaEnv*)calloc(1, sizeof(NovaEnv));
    if (!env) return NULL;
    env->parent = parent;
    return env;
}

static void env_free(NovaEnv* env) {
    if (!env) return;
    for (int i = 0; i < env->count; i++) {
        free(env->names[i]);
        nova_free_value(&env->values[i]);
    }
    free(env->names);
    free(env->values);
    free(env);
}

static char* dup_n(const char* s, int len) {
    char* out = (char*)malloc((size_t)len + 1);
    if (!out) return NULL;
    if (len > 0 && s != NULL) {
        memcpy(out, s, (size_t)len);
    }
    out[len] = '\0';
    return out;
}

static int env_find_local(const NovaEnv* env, const char* name, int len) {
    for (int i = 0; i < env->count; i++) {
        if ((int)strlen(env->names[i]) == len &&
            strncmp(env->names[i], name, (size_t)len) == 0) {
            return i;
        }
    }
    return -1;
}

static void env_set_local(NovaEnv* env, const char* name, int len, NovaValue value) {
    if (!env) return;
    int idx = env_find_local(env, name, len);
    NovaValue copied = clone_value(value);
    if (idx >= 0) {
        nova_free_value(&env->values[idx]);
        env->values[idx] = copied;
        return;
    }
    if (env->count >= env->capacity) {
        int next_cap = env->capacity == 0 ? 8 : env->capacity * 2;
        char** next_names = (char**)realloc(env->names, sizeof(char*) * (size_t)next_cap);
        NovaValue* next_vals = (NovaValue*)realloc(env->values, sizeof(NovaValue) * (size_t)next_cap);
        if (!next_names || !next_vals) {
            nova_free_value(&copied);
            return;
        }
        env->names = next_names;
        env->values = next_vals;
        env->capacity = next_cap;
    }
    char* name_copy = dup_n(name, len);
    if (!name_copy) {
        nova_free_value(&copied);
        return;
    }
    env->names[env->count] = name_copy;
    env->values[env->count] = copied;
    env->count++;
}

static int env_get(const NovaEnv* env, const char* name, int len, NovaValue* out) {
    const NovaEnv* cur = env;
    while (cur != NULL) {
        int idx = env_find_local(cur, name, len);
        if (idx >= 0) {
            *out = clone_value(cur->values[idx]);
            return 1;
        }
        cur = cur->parent;
    }
    return 0;
}

static void runtime_error(NovaEvaluator* eval, int line, const char* msg) {
    eval->had_error = 1;
    fprintf(stderr, "[line %d] Runtime error: %s\n", line, msg);
}

/* --- Expression & Statement Forward Declarations --- */

static NovaValue eval_expr(NovaEvaluator* eval, NovaEnv* env, const NovaExpr* expr);
static NovaExecResult exec_stmt(NovaEvaluator* eval, NovaEnv* env, const NovaStmt* stmt);

static int values_equal(NovaValue a, NovaValue b) {
    if (a.kind != b.kind) {
        if ((a.kind == VAL_NUMBER && b.kind == VAL_BOOL) ||
            (a.kind == VAL_BOOL && b.kind == VAL_NUMBER)) {
            double na = (a.kind == VAL_NUMBER) ? a.as.number_val : (a.as.bool_val ? 1.0 : 0.0);
            double nb = (b.kind == VAL_NUMBER) ? b.as.number_val : (b.as.bool_val ? 1.0 : 0.0);
            return na == nb;
        }
        return 0;
    }
    switch (a.kind) {
        case VAL_NONE:
            return 1;
        case VAL_BOOL:
            return a.as.bool_val == b.as.bool_val;
        case VAL_NUMBER:
            return a.as.number_val == b.as.number_val;
        case VAL_STRING:
            return a.as.string_val.length == b.as.string_val.length &&
                   memcmp(a.as.string_val.chars, b.as.string_val.chars, (size_t)a.as.string_val.length) == 0;
        case VAL_FUNC:
            return a.as.func_val.decl == b.as.func_val.decl;
        case VAL_NATIVE_FUNC:
            return a.as.native_fn == b.as.native_fn;
    }
    return 0;
}

static NovaValue eval_binary(NovaEvaluator* eval, NovaEnv* env, const NovaExpr* expr) {
    NovaTokenType op = expr->as.binary.op;

    if (op == TOK_AND) {
        NovaValue left = eval_expr(eval, env, expr->as.binary.left);
        if (!is_truthy(left)) {
            return left;
        }
        nova_free_value(&left);
        return eval_expr(eval, env, expr->as.binary.right);
    }
    if (op == TOK_OR) {
        NovaValue left = eval_expr(eval, env, expr->as.binary.left);
        if (is_truthy(left)) {
            return left;
        }
        nova_free_value(&left);
        return eval_expr(eval, env, expr->as.binary.right);
    }

    NovaValue left = eval_expr(eval, env, expr->as.binary.left);
    NovaValue right = eval_expr(eval, env, expr->as.binary.right);
    NovaValue res = val_none();

    if (op == TOK_EQ) {
        res = val_bool(values_equal(left, right));
    } else if (op == TOK_NEQ) {
        res = val_bool(!values_equal(left, right));
    } else if (op == TOK_LT || op == TOK_LTE || op == TOK_GT || op == TOK_GTE) {
        if (left.kind == VAL_NUMBER && right.kind == VAL_NUMBER) {
            double a = left.as.number_val;
            double b = right.as.number_val;
            if (op == TOK_LT) res = val_bool(a < b);
            else if (op == TOK_LTE) res = val_bool(a <= b);
            else if (op == TOK_GT) res = val_bool(a > b);
            else res = val_bool(a >= b);
        } else {
            runtime_error(eval, expr->line, "Comparison requires numeric operands");
        }
    } else if (op == TOK_PLUS) {
        if (left.kind == VAL_NUMBER && right.kind == VAL_NUMBER) {
            res = val_number(left.as.number_val + right.as.number_val);
        } else if (left.kind == VAL_STRING && right.kind == VAL_STRING) {
            int total = left.as.string_val.length + right.as.string_val.length;
            char* buf = (char*)malloc((size_t)total + 1);
            if (buf) {
                memcpy(buf, left.as.string_val.chars, (size_t)left.as.string_val.length);
                memcpy(buf + left.as.string_val.length, right.as.string_val.chars, (size_t)right.as.string_val.length);
                buf[total] = '\0';
                res.kind = VAL_STRING;
                res.as.string_val.chars = buf;
                res.as.string_val.length = total;
            }
        } else {
            runtime_error(eval, expr->line, "Invalid operands for '+'");
        }
    } else if (op == TOK_MINUS || op == TOK_STAR || op == TOK_SLASH || op == TOK_DSLASH ||
               op == TOK_PERCENT || op == TOK_CARET) {
        if (left.kind != VAL_NUMBER || right.kind != VAL_NUMBER) {
            runtime_error(eval, expr->line, "Arithmetic operator requires numbers");
        } else {
            double a = left.as.number_val;
            double b = right.as.number_val;
            if (op == TOK_MINUS) {
                res = val_number(a - b);
            } else if (op == TOK_STAR) {
                res = val_number(a * b);
            } else if (op == TOK_SLASH) {
                if (b == 0.0) runtime_error(eval, expr->line, "Division by zero");
                else res = val_number(a / b);
            } else if (op == TOK_DSLASH) {
                if (b == 0.0) runtime_error(eval, expr->line, "Floor division by zero");
                else res = val_number(floor(a / b));
            } else if (op == TOK_PERCENT) {
                if (b == 0.0) runtime_error(eval, expr->line, "Modulo by zero");
                else res = val_number(fmod(a, b));
            } else if (op == TOK_CARET) {
                res = val_number(pow(a, b));
            }
        }
    } else {
        runtime_error(eval, expr->line, "Unsupported binary operator");
    }

    nova_free_value(&left);
    nova_free_value(&right);
    return res;
}

NovaValue nova_call_value(NovaEvaluator* eval, NovaValue callee, int argc, const NovaValue* argv, int line) {
    if (!eval || eval->had_error) {
        return val_none();
    }

    if (callee.kind == VAL_NATIVE_FUNC) {
        if (!callee.as.native_fn) {
            runtime_error(eval, line, "Null native function pointer");
            return val_none();
        }
        return callee.as.native_fn(eval, argc, argv, eval->user_data);
    }

    if (callee.kind != VAL_FUNC || !callee.as.func_val.decl) {
        runtime_error(eval, line, "Attempted to call a non-function value");
        return val_none();
    }

    const NovaStmt* fn_decl = callee.as.func_val.decl;
    int expected_params = fn_decl->as.func_def.param_count;
    if (argc != expected_params) {
        runtime_error(eval, line, "Argument count mismatch in function call");
        return val_none();
    }

    NovaEnv* parent_env = callee.as.func_val.closure ? callee.as.func_val.closure : eval->globals;
    NovaEnv* call_env = env_new(parent_env);
    if (!call_env) {
        runtime_error(eval, line, "Out of memory creating function call scope");
        return val_none();
    }

    for (int i = 0; i < expected_params; i++) {
        NovaValue arg_copy = argc > 0 && argv ? clone_value(argv[i]) : val_none();
        env_set_local(call_env, fn_decl->as.func_def.params[i], fn_decl->as.func_def.param_lengths[i], arg_copy);
        nova_free_value(&arg_copy);
    }

    NovaExecResult body_res = exec_stmt(eval, call_env, fn_decl->as.func_def.body);
    NovaValue ret_val = (body_res.flow == FLOW_RETURN) ? body_res.value : val_none();

    env_free(call_env);
    return ret_val;
}

static NovaValue eval_call(NovaEvaluator* eval, NovaEnv* env, const NovaExpr* expr) {
    /* Built-in: print(...) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 5 &&
        strncmp(expr->as.call.callee->as.ident.start, "print", 5) == 0) {
        for (int i = 0; i < expr->as.call.arg_count; i++) {
            if (i > 0) putchar(' ');
            NovaValue arg_val = eval_expr(eval, env, expr->as.call.args[i]);
            nova_print_value(arg_val);
            nova_free_value(&arg_val);
        }
        putchar('\n');
        return val_none();
    }

    NovaValue callee = eval_expr(eval, env, expr->as.call.callee);
    if (eval->had_error) {
        nova_free_value(&callee);
        return val_none();
    }

    int argc = expr->as.call.arg_count;
    NovaValue* args = NULL;
    if (argc > 0) {
        args = (NovaValue*)calloc((size_t)argc, sizeof(NovaValue));
        if (!args) {
            nova_free_value(&callee);
            runtime_error(eval, expr->line, "Out of memory evaluating arguments");
            return val_none();
        }
        for (int i = 0; i < argc; i++) {
            args[i] = eval_expr(eval, env, expr->as.call.args[i]);
            if (eval->had_error) {
                for (int j = 0; j <= i; j++) {
                    nova_free_value(&args[j]);
                }
                free(args);
                nova_free_value(&callee);
                return val_none();
            }
        }
    }

    NovaValue result = nova_call_value(eval, callee, argc, args, expr->line);

    for (int i = 0; i < argc; i++) {
        nova_free_value(&args[i]);
    }
    free(args);
    nova_free_value(&callee);
    return result;
}

static NovaValue eval_expr(NovaEvaluator* eval, NovaEnv* env, const NovaExpr* expr) {
    if (!expr || eval->had_error) {
        return val_none();
    }

    switch (expr->kind) {
        case EXPR_LITERAL_NUMBER:
            return val_number(expr->as.number_val);
        case EXPR_LITERAL_STRING:
            return val_string_n(expr->as.string_val.start, expr->as.string_val.length);
        case EXPR_LITERAL_BOOL:
            return val_bool(expr->as.bool_val);
        case EXPR_LITERAL_NONE:
            return val_none();
        case EXPR_VAR: {
            NovaValue out;
            if (!env_get(env, expr->as.ident.start, expr->as.ident.length, &out)) {
                fprintf(stderr, "[line %d] Runtime error: Undefined variable '%.*s'\n",
                        expr->line, expr->as.ident.length, expr->as.ident.start);
                eval->had_error = 1;
                return val_none();
            }
            return out;
        }
        case EXPR_UNARY: {
            NovaValue right = eval_expr(eval, env, expr->as.unary.right);
            NovaValue res = val_none();
            if (expr->as.unary.op == TOK_NOT) {
                res = val_bool(!is_truthy(right));
            } else if (expr->as.unary.op == TOK_MINUS) {
                if (right.kind == VAL_NUMBER) res = val_number(-right.as.number_val);
                else runtime_error(eval, expr->line, "Unary '-' requires a number");
            } else if (expr->as.unary.op == TOK_PLUS) {
                if (right.kind == VAL_NUMBER) res = val_number(+right.as.number_val);
                else runtime_error(eval, expr->line, "Unary '+' requires a number");
            }
            nova_free_value(&right);
            return res;
        }
        case EXPR_BINARY:
            return eval_binary(eval, env, expr);
        case EXPR_CALL:
            return eval_call(eval, env, expr);
    }

    return val_none();
}

/* --- Statement Execution --- */

static NovaExecResult exec_normal(NovaValue v) {
    NovaExecResult r;
    r.flow = FLOW_NORMAL;
    r.value = v;
    return r;
}

static NovaExecResult exec_return(NovaValue v) {
    NovaExecResult r;
    r.flow = FLOW_RETURN;
    r.value = v;
    return r;
}

static NovaExecResult exec_stmt(NovaEvaluator* eval, NovaEnv* env, const NovaStmt* stmt) {
    if (!stmt || eval->had_error) {
        return exec_normal(val_none());
    }

    switch (stmt->kind) {
        case STMT_PASS:
            return exec_normal(val_none());

        case STMT_EXPR: {
            NovaValue v = eval_expr(eval, env, stmt->as.expr);
            nova_free_value(&v);
            return exec_normal(val_none());
        }

        case STMT_ASSIGN: {
            NovaValue rhs = eval_expr(eval, env, stmt->as.assign.value);
            if (eval->had_error) {
                nova_free_value(&rhs);
                return exec_normal(val_none());
            }

            if (stmt->as.assign.op == TOK_ASSIGN) {
                env_set_local(env, stmt->as.assign.name_start, stmt->as.assign.name_length, rhs);
            } else {
                NovaValue cur;
                if (!env_get(env, stmt->as.assign.name_start, stmt->as.assign.name_length, &cur)) {
                    runtime_error(eval, stmt->line, "Cannot compound-assign to undefined variable");
                    nova_free_value(&rhs);
                    return exec_normal(val_none());
                }
                NovaValue combined = val_none();
                if (stmt->as.assign.op == TOK_PLUS_EQ && cur.kind == VAL_NUMBER && rhs.kind == VAL_NUMBER) {
                    combined = val_number(cur.as.number_val + rhs.as.number_val);
                } else if (stmt->as.assign.op == TOK_MINUS_EQ && cur.kind == VAL_NUMBER && rhs.kind == VAL_NUMBER) {
                    combined = val_number(cur.as.number_val - rhs.as.number_val);
                } else {
                    runtime_error(eval, stmt->line, "Unsupported compound assignment types");
                }
                env_set_local(env, stmt->as.assign.name_start, stmt->as.assign.name_length, combined);
                nova_free_value(&cur);
                nova_free_value(&combined);
            }

            nova_free_value(&rhs);
            return exec_normal(val_none());
        }

        case STMT_RETURN: {
            NovaValue ret = stmt->as.return_value
                                ? eval_expr(eval, env, stmt->as.return_value)
                                : val_none();
            return exec_return(ret);
        }

        case STMT_IF: {
            NovaValue cond = eval_expr(eval, env, stmt->as.if_stmt.condition);
            int branch_true = is_truthy(cond);
            nova_free_value(&cond);

            if (branch_true) {
                return exec_stmt(eval, env, stmt->as.if_stmt.then_branch);
            }
            if (stmt->as.if_stmt.else_branch) {
                return exec_stmt(eval, env, stmt->as.if_stmt.else_branch);
            }
            return exec_normal(val_none());
        }

        case STMT_WHILE: {
            for (;;) {
                if (eval->had_error) break;
                NovaValue cond = eval_expr(eval, env, stmt->as.while_stmt.condition);
                int go = is_truthy(cond);
                nova_free_value(&cond);
                if (!go) break;

                NovaExecResult step = exec_stmt(eval, env, stmt->as.while_stmt.body);
                if (step.flow == FLOW_RETURN) {
                    return step;
                }
            }
            return exec_normal(val_none());
        }

        case STMT_FUNC_DEF: {
            NovaValue fn = val_func(stmt, env);
            env_set_local(env, stmt->as.func_def.name_start, stmt->as.func_def.name_length, fn);
            return exec_normal(val_none());
        }

        case STMT_BLOCK: {
            for (int i = 0; i < stmt->as.block.count; i++) {
                if (eval->had_error) break;
                NovaExecResult r = exec_stmt(eval, env, stmt->as.block.items[i]);
                if (r.flow == FLOW_RETURN) {
                    return r;
                }
            }
            return exec_normal(val_none());
        }
    }

    return exec_normal(val_none());
}

void nova_evaluator_init(NovaEvaluator* eval) {
    if (!eval) return;
    eval->globals = env_new(NULL);
    eval->user_data = NULL;
    eval->had_error = 0;
}

void nova_evaluator_free(NovaEvaluator* eval) {
    if (!eval) return;
    env_free(eval->globals);
    eval->globals = NULL;
    eval->user_data = NULL;
}

NovaValue nova_eval_program(NovaEvaluator* eval, const NovaProgram* program) {
    NovaValue last = val_none();
    if (!eval || !program) return last;
    for (int i = 0; i < program->count; i++) {
        if (eval->had_error) break;
        NovaExecResult r = exec_stmt(eval, eval->globals, program->statements[i]);
        nova_free_value(&last);
        last = r.value;
        if (r.flow == FLOW_RETURN) {
            break;
        }
    }
    return last;
}