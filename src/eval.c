#include "eval.h"
#include "mem.h"
#include "nova_atomic.h"
#include "nstr.h"
#include "lexer.h"

typedef struct {
    char** paths;
    int count;
} NovaModules;
#if defined(_MSC_VER)
#include <intrin.h>
#endif
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 실수 → 정수 변환을 범위 안으로 잘라서 한다. C 에서 범위 밖 실수를 (long) 등으로 바꾸면 정의되지 않은 동작이라
   (예: range(1e30), xs[1e20]) 끝값으로 막는다. NaN 은 0. 범위 안의 값은 (long)d 와 같다 */
static long dbl_to_long_sat(double d) {
    if (d != d) return 0;
    if (d >= (double)LONG_MAX) return LONG_MAX;
    if (d <= (double)LONG_MIN) return LONG_MIN;
    return (long)d;
}

static long long dbl_to_i64_sat(double d) {
    if (d != d) return 0;
    if (d >= 9223372036854775807.0) return LLONG_MAX;
    if (d <= -9223372036854775808.0) return LLONG_MIN;
    return (long long)d;
}

/* 실수 → long long 변환이 정의된 범위인지 (NaN · 무한대 · ±2^63 밖이면 0) */
static int double_fits_i64(double d) {
    return d == d && d >= -9223372036854775808.0 && d < 9223372036854775808.0;
}

typedef enum {
    FLOW_NORMAL = 0,
    FLOW_RETURN,
    FLOW_BREAK,
    FLOW_CONTINUE
} NovaFlowKind;

typedef struct {
    NovaFlowKind flow;
    NovaValue value;
} NovaExecResult;

/* vm.h (이 파일 맨 끝에서 include): make 함수 몸체를 바이트코드로 실행 */
static NovaExecResult vm_exec_function_body(NovaEvaluator* eval, NovaEnv* env, const NovaStmt* decl);
static NovaExecResult exec_try_finally(NovaEvaluator* eval, NovaEnv* env, const NovaStmt* stmt);
/* 함수 밖 (맨 위 코드 등) 의 while · for 를 바이트코드로. 돌렸으면 1 */
static int vm_try_loop(NovaEvaluator* eval, NovaEnv* env, const NovaStmt* stmt, NovaExecResult* out);

static void env_set_local(NovaEnv* env, const char* name, int len, NovaValue value);
static int env_get_raw(const NovaEnv* env, const char* name, int len, NovaValue* out);
static int env_get_in_eval(const NovaEvaluator* eval, const NovaEnv* env,
                           const char* name, int len, NovaValue* out);
static void runtime_error(NovaEvaluator* eval, int line, const char* msg);
static void runtime_error_typed(NovaEvaluator* eval, int line,
                                const char* type, int code, const char* msg);
static void runtime_errorf(NovaEvaluator* eval, int line, const char* fmt, ...);
static NovaValue eval_expr(NovaEvaluator* eval, NovaEnv* env, const NovaExpr* expr);
#if defined(_MSC_VER)
#define NOVA_NOINLINE __declspec(noinline)
#define NOVA_ALWAYS_INLINE __forceinline
#else
#define NOVA_NOINLINE __attribute__((noinline))
#define NOVA_ALWAYS_INLINE inline __attribute__((always_inline))
#endif
static NovaExecResult exec_stmt(NovaEvaluator* eval, NovaEnv* env, const NovaStmt* stmt);
static NOVA_NOINLINE NovaExecResult exec_stmt_slow(NovaEvaluator* eval, NovaEnv* env, const NovaStmt* stmt);
static NOVA_NOINLINE NovaExecResult exec_try(NovaEvaluator* eval, NovaEnv* env, const NovaStmt* stmt);
static NOVA_NOINLINE NovaExecResult exec_for_lazy_range(NovaEvaluator* eval, NovaEnv* env, const NovaStmt* stmt, const NovaExpr* call);
static NOVA_NOINLINE NovaExecResult exec_assign(NovaEvaluator* eval, NovaEnv* env, const NovaStmt* stmt);
static int call_has_named_args(const NovaExpr* call);
static NOVA_NOINLINE void nova_exec_import(NovaEvaluator* eval, const char* path, int line);
static int env_has_const(const NovaEnv* env, const char* name, int len);
static void env_mark_const(NovaEnv* env, const char* name, int len);
static NovaValue eval_call(NovaEvaluator* eval, NovaEnv* env, const NovaExpr* expr);
static int is_const_name(NovaEvaluator* eval, NovaEnv* env, const char* name, int len, int line);

/* --- OOP / Lambda / Error Helpers --- */

static NovaValue make_class_value(const NovaStmt* decl, NovaEnv* closure) {
    NovaClass* cls = (NovaClass*)calloc(1, sizeof(NovaClass));
    if (!cls) return nova_val_none();
    cls->name = nova_dup_n(decl->as.class_def.name_start, decl->as.class_def.name_length);
    cls->closure = closure;
    if (closure) {
        closure->ref_count++;
    }
    cls->decl = decl;
    if (decl) NOVA_RC_INC(&((NovaStmt*)decl)->ref_count); /* 프로그램 AST 가 지워져도 클래스(메서드 정의)는 살아 있게 */
    cls->ref_count = 1;
    nova_gc_track_class(cls);

    NovaValue v;
    memset(&v, 0, sizeof(v));
    v.kind = VAL_CLASS;
    v.as.class_val = cls;
    return v;
}

static NovaValue make_instance_value(NovaClass* cls) {
    if (cls && cls->closure) nova_heap_maybe_collect(cls->closure->heap);
    NovaInstance* inst = (NovaInstance*)calloc(1, sizeof(NovaInstance));
    if (!inst) return nova_val_none();
    inst->klass = cls;
    if (cls) cls->ref_count++;
    inst->ref_count = 1;
    nova_gc_track_instance(inst);

    NovaValue v;
    memset(&v, 0, sizeof(v));
    v.kind = VAL_INSTANCE;
    v.as.instance_val = inst;
    return v;
}

static NovaValue make_bound_method_value(NovaValue receiver, NovaValue method) {
    NovaBoundMethod* bm = (NovaBoundMethod*)calloc(1, sizeof(NovaBoundMethod));
    if (!bm) return nova_val_none();
    bm->receiver = nova_clone_value(receiver);
    bm->method = nova_clone_value(method);
    bm->ref_count = 1;

    NovaValue v;
    memset(&v, 0, sizeof(v));
    v.kind = VAL_BOUND_METHOD;
    v.as.bound_method_val = bm;
    return v;
}

/* 속성 이름(NUL 로 끝남)이 name[0..len) 과 같은지. strlen 없이 한 번에 비교 */
static inline int prop_name_eq(const char* pn, const char* name, int len) {
    for (int i = 0; i < len; i++) {
        if (pn[i] != name[i] || pn[i] == '\0') return 0;
    }
    return pn[len] == '\0';
}

static int instance_find_prop(const NovaInstance* inst, const char* name, int len) {
    if (!inst || !name || len < 0) return -1;
    for (int i = 0; i < inst->prop_count; i++) {
        /* 첫 글자가 다르면 아래 비교도 반드시 실패하므로 건너뛴다 (결과는 같다) */
        if (len > 0 && inst->prop_names[i][0] != name[0]) continue;
        if (prop_name_eq(inst->prop_names[i], name, len)) return i;
    }
    return -1;
}

/* 같은 코드 자리는 보통 같은 모양의 객체를 만나서, 지난번 칸부터 확인한다.
   한 객체 안에서 속성 이름은 겹치지 않으니 결과는 instance_find_prop 과 같다 */
static inline int instance_find_prop_hinted(const NovaInstance* inst, const char* name, int len, int* hint) {
    if (!inst || !name || len < 0) return -1;
    int h = NOVA_HINT_LOAD(hint) - 1;
    if (h >= 0 && h < inst->prop_count && prop_name_eq(inst->prop_names[h], name, len)) return h;
    int idx = instance_find_prop(inst, name, len);
    if (idx >= 0 && idx != h) NOVA_HINT_STORE(hint, idx + 1);
    return idx;
}

/* val 의 소유권을 넘겨받는다 (실패해도 val 은 여기서 놓는다). idx 는 미리 찾은 칸 (-1 = 없음) */
static int instance_set_prop_take_at(NovaEvaluator* eval, NovaInstance* inst, int idx,
                                     const char* name, int len, NovaValue cloned, int line);

static int instance_set_prop(NovaEvaluator* eval, NovaInstance* inst,
                             const char* name, int len, NovaValue val, int line) {
    if (!inst || !name || len < 0) return 0;
    int idx = instance_find_prop(inst, name, len);
    return instance_set_prop_take_at(eval, inst, idx, name, len, nova_clone_value(val), line);
}

static int instance_set_prop_take_at(NovaEvaluator* eval, NovaInstance* inst, int idx,
                                     const char* name, int len, NovaValue cloned, int line) {
    if (!inst || !name || len < 0) {
        nova_free_value(&cloned);
        return 0;
    }
    if (idx >= 0) {
        nova_free_value(&inst->prop_values[idx]);
        inst->prop_values[idx] = cloned;
        return 1;
    }
    if (inst->prop_count >= inst->prop_capacity) {
        int next_cap = inst->prop_capacity > 0 ? inst->prop_capacity * 2 : 8;
        char** next_names = (char**)realloc(inst->prop_names, sizeof(char*) * (size_t)next_cap);
        NovaValue* next_vals = (NovaValue*)realloc(inst->prop_values, sizeof(NovaValue) * (size_t)next_cap);
        if (!next_names || !next_vals) {
            if (next_names) inst->prop_names = next_names;
            if (next_vals) inst->prop_values = next_vals;
            nova_free_value(&cloned);
            runtime_error(eval, line, "Out of memory setting instance property");
            return 0;
        }
        inst->prop_names = next_names;
        inst->prop_values = next_vals;
        inst->prop_capacity = next_cap;
    }
    char* copy = nova_dup_n(name, len);
    if (!copy) {
        nova_free_value(&cloned);
        runtime_error(eval, line, "Out of memory copying property name");
        return 0;
    }
    inst->prop_names[inst->prop_count] = copy;
    inst->prop_values[inst->prop_count] = cloned;
    inst->prop_count++;
    return 1;
}

/* 메서드 찾기: 자기 클래스 → 부모 → 그 부모 … (owner 에 찾은 클래스) */
static const NovaStmt* class_find_method_owner(const NovaClass* cls, const char* name, int len, const NovaClass** owner) {
    for (int depth = 0; cls && depth < 64; cls = cls->base, depth++) {
        if (!cls->decl || cls->decl->kind != STMT_CLASS_DEF) continue;
        NovaStmt* const* methods = cls->decl->as.class_def.methods;
        int count = cls->decl->as.class_def.method_count;
        for (int i = 0; i < count; i++) {
            const NovaStmt* m = methods[i];
            if (m && m->kind == STMT_FUNC_DEF &&
                m->as.func_def.name_length == len &&
                strncmp(m->as.func_def.name_start, name, (size_t)len) == 0) {
                if (owner) *owner = cls;
                return m;
            }
        }
    }
    return NULL;
}



/* 이름을 복사하지 않고 dict 키로 쓰기 (읽기만) */
static NovaValue borrowed_key(const char* name, int len) {
    NovaValue k = nova_val_none();
    k.kind = VAL_STRING;
    k.as.string_val.chars = (char*)name;
    k.as.string_val.length = len;
    return k;
}

/* 클래스 변수 찾기 (부모까지). 없으면 NULL */
static NovaValue* class_find_var(const NovaClass* cls, const char* name, int len) {
    for (int depth = 0; cls && depth < 64; cls = cls->base, depth++) {
        if (!cls->vars) continue;
        NovaValue* v = nova_dict_get(cls->vars, borrowed_key(name, len));
        if (v) return v;
    }
    return NULL;
}

static int class_set_var(NovaClass* cls, const char* name, int len, NovaValue v) {
    if (!cls->vars) cls->vars = nova_dict_new();
    return cls->vars && nova_dict_set(cls->vars, borrowed_key(name, len), v);
}

static int instance_get_prop_or_method(NovaEvaluator* eval, NovaValue target,
                                     const char* name, int len,
                                     NovaValue* out, int line) {
    if (target.kind != VAL_INSTANCE || !target.as.instance_val) {
        runtime_error(eval, line, "Property access requires an instance");
        return 0;
    }
    NovaInstance* inst = target.as.instance_val;
    int idx = instance_find_prop(inst, name, len);
    if (idx >= 0) {
        *out = nova_clone_value(inst->prop_values[idx]);
        return 1;
    }
    const NovaClass* owner = inst->klass;
    const NovaStmt* method_decl = class_find_method_owner(inst->klass, name, len, &owner);
    if (method_decl) {
        NovaEnv* m_closure = owner && owner->closure ? owner->closure : eval->globals;
        NovaValue fn_val = nova_val_func(method_decl, m_closure);
        *out = make_bound_method_value(target, fn_val);
        nova_free_value(&fn_val);
        return 1;
    }
    const NovaValue* cv = class_find_var(inst->klass, name, len); /* 객체에 없으면 클래스 변수 */
    if (cv) {
        *out = nova_clone_value(*cv);
        return 1;
    }
    runtime_errorf(eval, line, "Undefined property '%.*s'", len, name);
    return 0;
}

static void set_last_error_msg(NovaEvaluator* eval, const char* msg) {
    if (!eval) return;
    free(eval->last_error_msg);
    eval->last_error_msg = msg ? nova_dup_n(msg, (int)strlen(msg)) : NULL;
}

static void set_last_error_type(NovaEvaluator* eval, const char* type) {
    if (!eval) return;
    free(eval->last_error_type);
    eval->last_error_type = type ? nova_dup_n(type, (int)strlen(type)) : NULL;
}

/* --- Global Scope Tracking --- */
static int env_is_declared_global(const NovaEnv* env, const char* name, int len) {
    if (!env || !name || len <= 0) return 0;
    for (int i = 0; i < env->global_count; i++) {
        if (env->global_name_lens[i] == len && env->global_names[i] &&
            memcmp(env->global_names[i], name, (size_t)len) == 0) {
            return 1;
        }
    }
    return 0;
}

/* Python 과 같은 나머지: 결과 부호가 나누는 수를 따른다 (-7 % 3 == 2). 각도 · 랩 순환 계산용 */
static double nova_mod(double a, double b) {
    /* 빠른 길: 둘 다 2^53 보다 작은 정수면 정수 나머지로 (fmod 와 결과가 같다, 0 의 부호까지) */
    if (fabs(a) < 9007199254740992.0 && fabs(b) < 9007199254740992.0) {
        long long ia = (long long)a, ib = (long long)b;
        if ((double)ia == a && (double)ib == b && ib != 0) {
            long long ir = ia % ib;
            if (ir == 0) return copysign(0.0, a);
            if ((ir < 0) != (ib < 0)) ir += ib;
            return (double)ir;
        }
    }
    double r = fmod(a, b);
    if (r != 0.0 && ((r < 0.0) != (b < 0.0))) r += b;
    return r;
}

static int env_find_local(const NovaEnv* env, const char* name, int len);
static int resolve_index(long n, double raw_idx, long* out_idx);

static void env_declare_global(NovaEvaluator* eval, NovaEnv* env, const char* name, int len, int line) {
    if (!eval || !env || !name || len <= 0) return;
    if (env == eval->globals) {
        return;
    }
    if (!env_is_declared_global(env, name, len)) {
        if (env->global_count >= env->global_capacity) {
            if (env->global_capacity > INT_MAX / 2) {
                runtime_error(eval, line, "Too many global declarations");
                return;
            }
            int next_capacity = env->global_capacity > 0 ? env->global_capacity * 2 : 4;
            char** next_names = (char**)malloc(sizeof(char*) * (size_t)next_capacity);
            int* next_lens = (int*)malloc(sizeof(int) * (size_t)next_capacity);
            if (!next_names || !next_lens) {
                free(next_names);
                free(next_lens);
                runtime_error(eval, line, "Out of memory growing global declarations");
                return;
            }
            if (env->global_count > 0) {
                memcpy(next_names, env->global_names,
                       sizeof(char*) * (size_t)env->global_count);
                memcpy(next_lens, env->global_name_lens,
                       sizeof(int) * (size_t)env->global_count);
            }
            free(env->global_names);
            free(env->global_name_lens);
            env->global_names = next_names;
            env->global_name_lens = next_lens;
            env->global_capacity = next_capacity;
        }

        char* copy = nova_dup_n(name, len);
        if (!copy) {
            runtime_error(eval, line, "Out of memory copying global name");
            return;
        }
        env->global_names[env->global_count] = copy;
        env->global_name_lens[env->global_count] = len;
        env->global_count++;
    }

    if (eval->globals && env_find_local(eval->globals, name, len) < 0) {
        env_set_local(eval->globals, name, len, nova_val_none());
    }
}

static int env_is_declared_nonlocal(const NovaEnv* env, const char* name, int len) {
    for (int i = 0; i < env->nonlocal_count; i++) {
        if (env->nonlocal_name_lens[i] == len && memcmp(env->nonlocal_names[i], name, (size_t)len) == 0) return 1;
    }
    return 0;
}

/* nonlocal 이름이 가리키는 바깥 함수의 env (전역은 아님). 없으면 NULL */
static NovaEnv* env_find_nonlocal_owner(const NovaEvaluator* eval, NovaEnv* env, const char* name, int len) {
    for (NovaEnv* e = env->parent; e && e != eval->globals; e = e->parent) {
        if (nova_env_find_name(e, name, len) >= 0) return e;
    }
    return NULL;
}

static NovaEnv* resolve_target_env_for_name(const NovaEvaluator* eval, NovaEnv* env,
                                            const char* name, int len) {
    if (eval && eval->globals && env && env != eval->globals &&
        env_is_declared_global(env, name, len)) {
        return eval->globals;
    }
    if (env && env->nonlocal_count > 0 && env_is_declared_nonlocal(env, name, len)) {
        NovaEnv* owner = env_find_nonlocal_owner(eval, env, name, len);
        if (owner) return owner;
    }
    return env;
}

static void env_declare_nonlocal(NovaEvaluator* eval, NovaEnv* env, const char* name, int len, int line) {
    if (env == eval->globals || !env_find_nonlocal_owner(eval, env, name, len)) {
        runtime_errorf(eval, line, "No binding for nonlocal '%.*s' found", len, name);
        return;
    }
    if (env_is_declared_nonlocal(env, name, len)) return;
    char** nn = (char**)realloc(env->nonlocal_names, sizeof(char*) * (size_t)(env->nonlocal_count + 1));
    if (nn) env->nonlocal_names = nn;
    int* nl = (int*)realloc(env->nonlocal_name_lens, sizeof(int) * (size_t)(env->nonlocal_count + 1));
    if (nl) env->nonlocal_name_lens = nl;
    char* copy = nova_dup_n(name, len);
    if (!nn || !nl || !copy) {
        free(copy);
        runtime_error(eval, line, "Out of memory in nonlocal");
        return;
    }
    env->nonlocal_names[env->nonlocal_count] = copy;
    env->nonlocal_name_lens[env->nonlocal_count] = len;
    env->nonlocal_count++;
}

static NovaValue string_unescape_val(const char* src, int len) {
    if (!src || len <= 0) {
        return nova_val_string_n("", 0);
    }
    /* 빠른 길: 백슬래시가 없으면 그대로 복사 */
    if (!memchr(src, '\\', (size_t)len)) {
        return nova_val_string_n(src, len);
    }

    char* buf = (char*)malloc((size_t)len + 1);
    if (!buf) {
        return nova_val_none();
    }

    int out_len = 0;
    for (int i = 0; i < len; i++) {
        char c = src[i];
        if (c == '\\' && i + 1 < len) {
            char next = src[++i];
            switch (next) {
                case 'n':  buf[out_len++] = '\n'; break;
                case 't':  buf[out_len++] = '\t'; break;
                case 'r':  buf[out_len++] = '\r'; break;
                case '\\': buf[out_len++] = '\\'; break;
                case '"':  buf[out_len++] = '"';  break;
                case '0':  buf[out_len++] = '\0'; break;
                default:
                    buf[out_len++] = next;
                    break;
            }
        } else {
            buf[out_len++] = c;
        }
    }
    buf[out_len] = '\0';

    NovaValue out;
    memset(&out, 0, sizeof(out));
    out.kind = VAL_STRING;
    out.as.string_val.chars = buf;
    out.as.string_val.length = out_len;
    return out;
}

static NovaValue string_concat_val(const char* a, int a_len, const char* b, int b_len) {
    if (a_len < 0) a_len = 0;
    if (b_len < 0) b_len = 0;
    long total_long = (long)a_len + (long)b_len;
    if (total_long < 0 || total_long > INT_MAX) {
        return nova_val_none();
    }
    int total = (int)total_long;
    char* buf = (char*)malloc((size_t)total + 1);
    if (!buf) {
        return nova_val_none();
    }
    if (a_len > 0 && a) {
        memcpy(buf, a, (size_t)a_len);
    }
    if (b_len > 0 && b) {
        memcpy(buf + a_len, b, (size_t)b_len);
    }
    buf[total] = '\0';

    NovaValue out;
    memset(&out, 0, sizeof(out));
    out.kind = VAL_STRING;
    out.as.string_val.chars = buf;
    out.as.string_val.length = total;
    return out;
}

static int eval_numeric_compound(NovaEvaluator* eval, NovaTokenType op,
                                 NovaValue cur, NovaValue rhs, int line, NovaValue* out) {
    if (cur.kind != VAL_NUMBER || rhs.kind != VAL_NUMBER) {
        runtime_error(eval, line, "Compound arithmetic assignment requires numeric operands");
        return 0;
    }
    double a = cur.as.number_val;
    double b = rhs.as.number_val;

    if (op == TOK_PLUS_EQ) {
        *out = nova_val_number(a + b);
        return 1;
    }
    if (op == TOK_MINUS_EQ) {
        *out = nova_val_number(a - b);
        return 1;
    }
    if (op == TOK_STAR_EQ) {
        *out = nova_val_number(a * b);
        return 1;
    }
    if (op == TOK_SLASH_EQ) {
        if (b == 0.0) {
            runtime_error(eval, line, "Division by zero in '/='");
            return 0;
        }
        *out = nova_val_number(a / b);
        return 1;
    }
    if (op == TOK_DSLASH_EQ) {
        if (b == 0.0) {
            runtime_error(eval, line, "Floor division by zero in '//='");
            return 0;
        }
        *out = nova_val_number(floor(a / b));
        return 1;
    }
    if (op == TOK_PERCENT_EQ) {
        if (b == 0.0) {
            runtime_error(eval, line, "Modulo by zero in '%='");
            return 0;
        }
        *out = nova_val_number(nova_mod(a, b));
        return 1;
    }
    if (op == TOK_CARET_EQ) {
        *out = nova_val_number(pow(a, b));
        return 1;
    }

    runtime_error(eval, line, "Unsupported compound assignment operator");
    return 0;
}

/* 변수가 직접 바인딩된 NovaList*를 CoW로 분리한 뒤 대상 환경에도 반영 */

/* 리스트 · dict 공통: 고칠 수 있는 그릇인지 · 그 객체 주소 · 공유돼 있으면 칸 안에서 복사 */
static int is_container(NovaValue v) {
    return (v.kind == VAL_LIST && v.as.list_val) || (v.kind == VAL_DICT && v.as.dict_val);
}
static const void* container_id(NovaValue v) {
    return v.kind == VAL_LIST ? (const void*)v.as.list_val : v.kind == VAL_DICT ? (const void*)v.as.dict_val : NULL;
}
static int container_detach(NovaValue* slot) {
    if (slot->kind == VAL_LIST) {
        return slot->as.list_val->ref_count <= 1 || nova_list_detach_for_mutation(&slot->as.list_val);
    }
    if (slot->kind == VAL_DICT) {
        return slot->as.dict_val->ref_count <= 1 || nova_dict_detach_for_mutation(&slot->as.dict_val);
    }
    return 1;
}

/* lvalue 식(변수 · m[i] · d["k"] · obj.prop 와 그 조합)이 가리키는 실제 값 칸을 찾는다.
   가는 길에 공유된 리스트 · dict(ref_count > 1)는 그 칸 안에서 복사(CoW)해 두므로, 돌려준 칸은 바로 고쳐도 된다.
   임시 값이라 칸이 없으면 NULL (오류 아님) */
static NovaValue* resolve_mut_slot(NovaEvaluator* eval, NovaEnv* env, const NovaExpr* e, int line) {
    if (!e || eval->had_error) return NULL;
    if (e->kind == EXPR_VAR) {
        const char* name = e->as.ident.start;
        int len = e->as.ident.length;
        NovaEnv* w = resolve_target_env_for_name(eval, env, name, len);
        if (w == env && env_find_local(env, name, len) < 0) {
            NovaEnv* owner = env ? env->parent : NULL;
            while (owner && env_find_local(owner, name, len) < 0) owner = owner->parent;
            if (owner) w = owner;
        }
        if (!w) return NULL;
        int idx = env_find_local(w, name, len);
        return idx >= 0 ? &w->values[idx] : NULL;
    }
    if (e->kind == EXPR_INDEX) {
        /* 인덱스 · 키를 먼저 계산 (함수 호출 등으로 그릇이 바뀌어도 칸 포인터가 안 깨지게) */
        NovaValue iv = eval_expr(eval, env, e->as.index.index);
        if (eval->had_error) {
            nova_free_value(&iv);
            return NULL;
        }
        NovaValue* parent = resolve_mut_slot(eval, env, e->as.index.target, line);
        NovaValue* out = NULL;
        if (parent && is_container(*parent)) {
            if (!container_detach(parent)) {
                runtime_error(eval, line, "Out of memory detaching shared value");
            } else if (parent->kind == VAL_LIST && iv.kind == VAL_NUMBER) {
                long i = 0;
                if (resolve_index(parent->as.list_val->count, iv.as.number_val, &i)) {
                    out = &parent->as.list_val->items[i];
                }
            } else if (parent->kind == VAL_DICT) {
                out = nova_dict_get(parent->as.dict_val, iv);
            }
        }
        nova_free_value(&iv);
        return out;
    }
    if (e->kind == EXPR_GET_PROP) {
        NovaValue obj = eval_expr(eval, env, e->as.prop.target);
        if (!eval->had_error && obj.kind == VAL_CLASS && obj.as.class_val) {
            /* 클래스.목록.push(x): 클래스 변수 자리 (물려받은 것도 그 자리를 고친다) */
            NovaValue* cslot = obj.as.class_val->ref_count > 1
                ? class_find_var(obj.as.class_val, e->as.prop.name_start, e->as.prop.name_length) : NULL;
            nova_free_value(&obj);
            return cslot;
        }
        if (eval->had_error || obj.kind != VAL_INSTANCE || !obj.as.instance_val) {
            nova_free_value(&obj);
            return NULL;
        }
        NovaInstance* inst = obj.as.instance_val;
        NovaValue* slot = NULL;
        /* 다른 곳(변수 등)에서도 들고 있는 객체여야 칸이 계속 살아 있다 */
        if (inst->ref_count > 1) {
            for (int k = 0; k < inst->prop_count; k++) {
                if (prop_name_eq(inst->prop_names[k], e->as.prop.name_start, e->as.prop.name_length)) {
                    slot = &inst->prop_values[k];
                    break;
                }
            }
            if (!slot) {
                /* self.목록.push(x) 인데 목록이 클래스 변수: 객체에 자기 것을 만들고 고친다 (다른 객체와 안 섞임) */
                const NovaValue* cv = class_find_var(inst->klass, e->as.prop.name_start, e->as.prop.name_length);
                if (cv) {
                    NovaValue own = nova_clone_value(*cv);
                    instance_set_prop(eval, inst, e->as.prop.name_start, e->as.prop.name_length, own, line);
                    nova_free_value(&own);
                    int at = instance_find_prop(inst, e->as.prop.name_start, e->as.prop.name_length);
                    if (at >= 0) slot = &inst->prop_values[at];
                }
            }
        }
        nova_free_value(&obj);
        return slot;
    }
    return NULL;
}

/* push/pop/insert/sort/m[i] = v/d[k] = v 처럼 리스트 · dict 를 그 자리에서 고치기 전에 부른다.
   target 은 arg 식을 계산한 값. 성공하면 target 이 원래 칸의 그릇과 같은 것을 가리킨다 */
static int cow_prepare_target(NovaEvaluator* eval, NovaEnv* env, const NovaExpr* arg,
                              NovaValue* target, int line) {
    if (arg && is_container(*target) &&
        (arg->kind == EXPR_VAR || arg->kind == EXPR_INDEX || arg->kind == EXPR_GET_PROP)) {
        const void* seen = container_id(*target);
        NovaValue keep = *target; /* 칸을 찾는 동안 우리 임시 참조가 끼지 않게 놓되, 객체는 살려 둔다 */
        *target = nova_val_none();
        NovaValue* slot = resolve_mut_slot(eval, env, arg, line);
        if (eval->had_error) {
            nova_free_value(&keep);
            return 0;
        }
        if (slot && is_container(*slot) && container_id(*slot) == seen) {
            nova_free_value(&keep); /* 이제 칸 쪽 참조만 남는다 */
            if (!container_detach(slot)) {
                runtime_error(eval, line, "Out of memory detaching shared value");
                return 0;
            }
            *target = nova_clone_value(*slot);
            return 1;
        }
        /* 칸을 못 찾음 (임시 값): 복사본에만 반영 */
        *target = keep;
    }
    if (is_container(*target) && !container_detach(target)) {
        runtime_error(eval, line, "Out of memory detaching shared value");
        return 0;
    }
    return 1;
}

static NovaList* list_concat_new(const NovaList* a, const NovaList* b) {
    if (!a || a->ref_count <= 0 || !b || b->ref_count <= 0) return NULL;
    long total_long = (long)a->count + (long)b->count;
    if (total_long < 0 || total_long > INT_MAX) return NULL;
    int total = (int)total_long;
    NovaList* out = nova_list_new(total > 0 ? total : 0);
    if (!out) return NULL;

    for (int i = 0; i < a->count; i++) {
        if (!nova_list_append(out, a->items[i])) {
            nova_list_release(out);
            return NULL;
        }
    }
    for (int i = 0; i < b->count; i++) {
        if (!nova_list_append(out, b->items[i])) {
            nova_list_release(out);
            return NULL;
        }
    }
    return out;
}

static NovaList* list_repeat_new(const NovaList* src, long count) {
    if (!src || src->ref_count <= 0 || count < 0) return NULL;
    if (count == 0 || src->count == 0) {
        return nova_list_new(0);
    }
    if (count > LONG_MAX / (long)src->count) return NULL;
    long total_long = (long)src->count * count;
    if (total_long < 0 || total_long > INT_MAX) return NULL;
    int total = (int)total_long;
    NovaList* out = nova_list_new(total);
    if (!out) return NULL;

    for (long r = 0; r < count; r++) {
        for (int i = 0; i < src->count; i++) {
            if (!nova_list_append(out, src->items[i])) {
                nova_list_release(out);
                return NULL;
            }
        }
    }
    return out;
}

/* 200 겹보다 깊은 리스트는 비교할 수 없는 값으로 본다 (C 스택 보호) */
static int compare_sortable_at(NovaValue a, NovaValue b, int* out_cmp, int depth) {
    if (a.kind != b.kind) {
        return 0;
    }
    if (a.kind == VAL_NUMBER) {
        if (isnan(a.as.number_val) || isnan(b.as.number_val)) {
            return 0;
        }
        if (a.as.number_val < b.as.number_val) *out_cmp = -1;
        else if (a.as.number_val > b.as.number_val) *out_cmp = 1;
        else *out_cmp = 0;
        return 1;
    }
    if (a.kind == VAL_STRING) {
        const char* sa = a.as.string_val.chars ? a.as.string_val.chars : "";
        const char* sb = b.as.string_val.chars ? b.as.string_val.chars : "";
        int la = a.as.string_val.length;
        int lb = b.as.string_val.length;
        int min_len = la < lb ? la : lb;
        int c = min_len > 0 ? memcmp(sa, sb, (size_t)min_len) : 0;
        if (c == 0) {
            if (la < lb) c = -1;
            else if (la > lb) c = 1;
        }
        *out_cmp = c;
        return 1;
    }
    if (a.kind == VAL_LIST && a.as.list_val && b.as.list_val && depth < 200) {
        /* 리스트는 앞에서부터 (key=lambda c: [c.pos, c.name] 처럼 여러 기준) */
        int na = a.as.list_val->count, nb = b.as.list_val->count;
        for (int i = 0; i < na && i < nb; i++) {
            int c = 0;
            if (!compare_sortable_at(a.as.list_val->items[i], b.as.list_val->items[i], &c, depth + 1)) return 0;
            if (c != 0) {
                *out_cmp = c;
                return 1;
            }
        }
        *out_cmp = (na > nb) - (na < nb);
        return 1;
    }
    return 0;
}

static int compare_sortable_values(NovaValue a, NovaValue b, int* out_cmp) {
    return compare_sortable_at(a, b, out_cmp, 0);
}

/* 정렬 · min · max 공통: key 함수 결과로 비교한 순서 (안정 정렬). 실패하면 NULL + 오류 */
static int* keyed_order(NovaEvaluator* eval, const NovaValue* items, int n, NovaValue keyfn,
                        int reverse, int line, const char* who) {
    NovaValue* keys = (NovaValue*)calloc((size_t)(n > 0 ? n : 1), sizeof(NovaValue));
    int* idx = (int*)malloc(sizeof(int) * (size_t)(n > 0 ? n : 1));
    int* tmp = (int*)malloc(sizeof(int) * (size_t)(n > 0 ? n : 1));
    int ok = keys && idx && tmp;
    for (int i = 0; ok && i < n; i++) {
        idx[i] = i;
        keys[i] = keyfn.kind == VAL_NONE ? nova_clone_value(items[i])
                                         : nova_call_value(eval, keyfn, 1, &items[i], line);
        if (eval->had_error) ok = 0;
    }
    /* 아래에서 위로 병합 정렬 */
    for (int width = 1; ok && width < n; width *= 2) {
        for (int lo = 0; ok && lo < n; lo += 2 * width) {
            int mid = lo + width < n ? lo + width : n;
            int hi = lo + 2 * width < n ? lo + 2 * width : n;
            int a = lo, b = mid, k = lo;
            while (a < mid && b < hi) {
                int c = 0;
                if (!compare_sortable_values(keys[idx[a]], keys[idx[b]], &c)) {
                    ok = 0;
                    break;
                }
                if (reverse) c = -c;
                tmp[k++] = (c <= 0) ? idx[a++] : idx[b++];
            }
            while (ok && a < mid) tmp[k++] = idx[a++];
            while (ok && b < hi) tmp[k++] = idx[b++];
            if (ok) memcpy(idx + lo, tmp + lo, sizeof(int) * (size_t)(hi - lo));
        }
    }
    if (!ok && !eval->had_error) {
        char msg[128];
        snprintf(msg, sizeof msg, "%s() needs comparable values (numbers, strings or lists of them)", who);
        runtime_error(eval, line, keys && idx && tmp ? msg : "Out of memory sorting");
    }
    if (keys) {
        for (int i = 0; i < n; i++) nova_free_value(&keys[i]);
    }
    free(keys);
    free(tmp);
    if (!ok) {
        free(idx);
        return NULL;
    }
    return idx;
}

static int resolve_index(long n, double raw_idx, long* out_idx) {
    if (!isfinite(raw_idx)) {
        return 0;
    }
    long idx = dbl_to_long_sat(trunc(raw_idx));
    if (fabs(raw_idx - (double)idx) >= 1e-12) {
        return 0;
    }
    if (idx < 0) {
        idx += n;
    }
    if (idx < 0 || idx >= n) {
        return 0;
    }
    *out_idx = idx;
    return 1;
}

static int is_truthy(NovaValue v) {
    switch (v.kind) {
        case VAL_NONE:
            return 0;
        case VAL_BOOL:
            return v.as.bool_val != 0;
        case VAL_NUMBER:
            return !isnan(v.as.number_val) && v.as.number_val != 0.0;
        case VAL_STRING:
            return v.as.string_val.length > 0;
        case VAL_LIST:
            return v.as.list_val && v.as.list_val->count > 0;
        case VAL_DICT:
            return v.as.dict_val && v.as.dict_val->count > 0;
        case VAL_FUNC:
        case VAL_NATIVE_FUNC:
        case VAL_CLASS:
        case VAL_INSTANCE:
        case VAL_BOUND_METHOD:
            return 1;
        default:
            return 0;
    }
}

/* 값을 글자로 (print · str() · join · f-string 이 모두 이걸 쓴다).
   quoted: 리스트 · dict 안에서처럼 문자열에 따옴표 */
static void value_append(NovaStrBuf* sb, NovaValue val, int quoted, int depth) {
    char num[64];
    if (depth > 64) { /* 자기 자신을 담은 리스트 등 */
        nova_sb_append_cstr(sb, "...");
        return;
    }
    switch (val.kind) {
        case VAL_NONE:
            nova_sb_append_cstr(sb, "None");
            break;
        case VAL_BOOL:
            nova_sb_append_cstr(sb, val.as.bool_val ? "True" : "False");
            break;
        case VAL_NUMBER:
            nova_sb_append(sb, num, nova_format_number(val.as.number_val, num, sizeof num));
            break;
        case VAL_STRING:
            if (quoted) nova_sb_append_char(sb, '"');
            nova_sb_append(sb, val.as.string_val.chars, val.as.string_val.length);
            if (quoted) nova_sb_append_char(sb, '"');
            break;
        case VAL_LIST:
            nova_sb_append_char(sb, '[');
            if (val.as.list_val) {
                for (int i = 0; i < val.as.list_val->count; i++) {
                    if (i > 0) nova_sb_append_cstr(sb, ", ");
                    value_append(sb, val.as.list_val->items[i], 1, depth + 1);
                }
            }
            nova_sb_append_char(sb, ']');
            break;
        case VAL_DICT:
            nova_sb_append_char(sb, '{');
            if (val.as.dict_val) {
                for (int i = 0; i < val.as.dict_val->count; i++) {
                    if (i > 0) nova_sb_append_cstr(sb, ", ");
                    value_append(sb, val.as.dict_val->keys[i], 1, depth + 1);
                    nova_sb_append_cstr(sb, ": ");
                    value_append(sb, val.as.dict_val->values[i], 1, depth + 1);
                }
            }
            nova_sb_append_char(sb, '}');
            break;
        case VAL_FUNC:
        case VAL_NATIVE_FUNC:
        case VAL_BOUND_METHOD:
            nova_sb_append_cstr(sb, "<function>");
            break;
        case VAL_CLASS:
            nova_sb_append_cstr(sb, "<class ");
            nova_sb_append_cstr(sb, (val.as.class_val && val.as.class_val->name) ? val.as.class_val->name : "Class");
            nova_sb_append_char(sb, '>');
            break;
        case VAL_INSTANCE:
            nova_sb_append_char(sb, '<');
            nova_sb_append_cstr(sb, (val.as.instance_val && val.as.instance_val->klass &&
                                     val.as.instance_val->klass->name)
                                        ? val.as.instance_val->klass->name : "Instance");
            nova_sb_append_cstr(sb, " instance>");
            break;
    }
}

/* 값 → 새 C 문자열 (free 는 호출한 쪽) */
static char* value_to_text(NovaValue v, int quoted, int* out_len) {
    NovaStrBuf sb;
    nova_sb_init(&sb);
    value_append(&sb, v, quoted, 0);
    return nova_sb_take(&sb, out_len);
}

static int spec_has_align(const char* spec) {
    if (!spec || !spec[0]) return 0;
    return spec[0] == '<' || spec[0] == '>' || spec[0] == '^' ||
           (spec[1] == '<' || spec[1] == '>' || spec[1] == '^');
}

/* 형식 지정: [[채움]정렬][+][0][너비][,][.자리수][종류]  (Python format 과 같은 모양)
   정렬 < > ^, 종류 f e g d % x s.  예) ".1f" "5.2f" ">8" "^10" "," "+.3f" "03d" ".0%" */
static int format_with_spec(NovaStrBuf* out, NovaValue v, const char* spec) {
    char fill = ' ', align = 0, sign = 0, type = 0;
    int zero = 0, width = 0, comma = 0, prec = -1;
    const char* p = spec ? spec : "";
    if (p[0] && (p[1] == '<' || p[1] == '>' || p[1] == '^')) {
        fill = p[0];
        align = p[1];
        p += 2;
    } else if (p[0] == '<' || p[0] == '>' || p[0] == '^') {
        align = *p++;
    }
    if (*p == '+' || *p == '-' || *p == ' ') sign = *p++;
    if (*p == '0') {
        zero = 1;
        p++;
    }
    while (*p >= '0' && *p <= '9') { if (width <= 100000) width = width * 10 + (*p - '0'); p++; } /* 너무 긴 숫자: 넘침 대신 아래 한도에서 거절 */
    if (*p == ',') {
        comma = 1;
        p++;
    }
    if (*p == '.') {
        p++;
        prec = 0;
        while (*p >= '0' && *p <= '9') { if (prec <= 100000) prec = prec * 10 + (*p - '0'); p++; }
    }
    if (*p) type = *p++;
    if (*p || width > 1000 || prec > 100) return 0; /* 모르는 형식 */

    NovaStrBuf body;
    nova_sb_init(&body);
    int is_num = (v.kind == VAL_NUMBER);
    if (type && type != 's' && !is_num) {
        nova_sb_free(&body);
        return 0;
    }
    if (is_num && type != 's') {
        double x = v.as.number_val;
        char buf[160];
        char flag[2] = {sign == '+' ? '+' : sign == ' ' ? ' ' : 0, 0};
        if (type == 'f' || type == 'e' || type == 'g') {
            char f[16];
            snprintf(f, sizeof f, "%%%s.%d%c", flag, prec < 0 ? 6 : prec, type);
            snprintf(buf, sizeof buf, f, x);
        } else if (type == '%') {
            char f[16];
            snprintf(f, sizeof f, "%%%s.%df%%%%", flag, prec < 0 ? 6 : prec);
            snprintf(buf, sizeof buf, f, x * 100.0);
        } else if (type == 'd') {
            if (x != trunc(x)) {
                nova_sb_free(&body);
                return 0;
            }
            snprintf(buf, sizeof buf, sign == '+' ? "%+.0f" : "%.0f", x);
        } else if (type == 'x') {
            snprintf(buf, sizeof buf, "%llx", (unsigned long long)dbl_to_i64_sat(x));
        } else if (prec >= 0) { /* 종류 없이 .2 → 유효숫자처럼 고정 소수 */
            snprintf(buf, sizeof buf, sign == '+' ? "%+.*f" : "%.*f", prec, x);
        } else {
            nova_format_number(x, buf, sizeof buf);
            if (sign == '+' && x >= 0) {
                memmove(buf + 1, buf, strlen(buf) + 1);
                buf[0] = '+';
            }
        }
        if (comma) { /* 정수 부분에 천 단위 쉼표 */
            char* dot = strpbrk(buf, ".e%");
            int intlen = dot ? (int)(dot - buf) : (int)strlen(buf);
            int start = (buf[0] == '-' || buf[0] == '+') ? 1 : 0;
            nova_sb_append(&body, buf, start);
            int digits = intlen - start;
            for (int i = 0; i < digits; i++) {
                if (i > 0 && (digits - i) % 3 == 0) nova_sb_append_char(&body, ',');
                nova_sb_append_char(&body, buf[start + i]);
            }
            nova_sb_append_cstr(&body, buf + intlen);
        } else {
            nova_sb_append_cstr(&body, buf);
        }
        if (!align) align = '>';
    } else {
        value_append(&body, v, 0, 0);
        if (prec >= 0 && v.kind == VAL_STRING) { /* 문자열 .5 → 앞 5 글자 */
            int keep = nova_utf8_offset(body.data ? body.data : "", body.len, prec);
            body.len = keep;
            if (body.data) body.data[keep] = '\0';
        }
        if (!align) align = '<';
    }
    int shown = nova_utf8_count(body.data ? body.data : "", body.len);
    int pad = width > shown ? width - shown : 0;
    if (zero && is_num && !spec_has_align(spec)) {
        /* 0 채우기: 부호 뒤에 */
        int sgn = body.len > 0 && (body.data[0] == '-' || body.data[0] == '+');
        nova_sb_append(out, body.data, sgn);
        for (int i = 0; i < pad; i++) nova_sb_append_char(out, '0');
        nova_sb_append(out, body.data + sgn, body.len - sgn);
    } else {
        int left = align == '<' ? 0 : align == '^' ? pad / 2 : pad;
        for (int i = 0; i < left; i++) nova_sb_append_char(out, fill);
        nova_sb_append(out, body.data, body.len);
        for (int i = 0; i < pad - left; i++) nova_sb_append_char(out, fill);
    }
    nova_sb_free(&body);
    return 1;
}

/* stdlib 의 format(값, "형식") */
char* nova_format_value(NovaValue v, const char* spec, int* out_len) {
    NovaStrBuf sb;
    nova_sb_init(&sb);
    if (!format_with_spec(&sb, v, spec)) {
        nova_sb_free(&sb);
        return NULL;
    }
    return nova_sb_take(&sb, out_len);
}

void nova_raise(NovaEvaluator* eval, const char* msg) {
    if (eval) runtime_error(eval, eval->current_line, msg ? msg : "Runtime error");
}

void nova_raise_typed(NovaEvaluator* eval, const char* type, int code, const char* msg) {
    if (eval) {
        runtime_error_typed(eval, eval->current_line,
                            type && type[0] ? type : "RuntimeError",
                            code, msg ? msg : "Runtime error");
    }
}

/* stdlib.c 가 쓰는 값 → 글자 */
char* nova_value_to_text(NovaValue v, int quoted, int* out_len) {
    return value_to_text(v, quoted, out_len);
}
int nova_values_equal(NovaValue a, NovaValue b);
int nova_is_truthy(NovaValue v) {
    return is_truthy(v);
}

void nova_print_value(NovaValue val) {
    int n = 0;
    char* t = value_to_text(val, 0, &n);
    if (t) {
        fwrite(t, 1, (size_t)n, stdout);
        free(t);
    }
}

/* --- Environment (Scope) --- */

static int env_find_local(const NovaEnv* env, const char* name, int len) {
    return nova_env_find_name(env, name, len);
}

static void env_set_local(NovaEnv* env, const char* name, int len, NovaValue value) {
    if (!env || !name || len < 0) return;
    int idx = env_find_local(env, name, len);
    NovaValue copied = nova_clone_value(value);
    if (idx >= 0) {
        nova_free_value(&env->values[idx]);
        env->values[idx] = copied;
        return;
    }
    if (env->count >= env->capacity) {
        int next_cap = 8;
        if (env->capacity > 0) {
            if (env->capacity > INT_MAX / 2) {
                nova_free_value(&copied);
                return;
            }
            next_cap = env->capacity * 2;
        }
        char** next_names = (char**)realloc(env->names, sizeof(char*) * (size_t)next_cap);
        if (!next_names) {
            nova_free_value(&copied);
            return;
        }
        env->names = next_names;

        int* next_name_lens = (int*)realloc(env->name_lens, sizeof(int) * (size_t)next_cap);
        if (!next_name_lens) {
            nova_free_value(&copied);
            return;
        }
        env->name_lens = next_name_lens;

        NovaValue* next_vals = (NovaValue*)realloc(env->values, sizeof(NovaValue) * (size_t)next_cap);
        if (!next_vals) {
            nova_free_value(&copied);
            return;
        }
        env->values = next_vals;
        env->capacity = next_cap;
    }
    char* name_copy = nova_dup_n(name, len);
    if (!name_copy) {
        nova_free_value(&copied);
        return;
    }
    env->names[env->count] = name_copy;
    env->name_lens[env->count] = len;
    env->values[env->count] = copied;
    env->count++;
    nova_env_index_add(env, env->count - 1);
}

/* 이 env 에서 이름의 칸 번호를 찾는다. *hint 는 AST 노드에 둔 기억(지난번 칸 번호 + 1, 0 = 모름).
   기억한 칸의 이름이 맞을 때만 쓰고 아니면 원래대로 찾으므로 결과는 nova_env_find_name 과 같다
   (한 env 안에서 이름은 겹치지 않는다) */
static inline int env_find_local_hint(const NovaEnv* env, const char* name, int len, int* hint) {
    int h = NOVA_HINT_LOAD(hint) - 1;
    if (h >= 0 && h < env->count && env->name_lens[h] == len) {
        /* 변수 이름은 짧아서 memcmp 호출보다 직접 비교가 빠르다 */
        const char* a = env->names[h];
        int i = 0;
        while (i < len && a[i] == name[i]) i++;
        if (i == len) return h;
    }
    int idx = nova_env_find_name(env, name, len);
    if (idx >= 0) NOVA_HINT_STORE(hint, idx + 1);
    return idx;
}

/* env_set_local 과 같지만 값을 복사하지 않고 가져간다 (*value 는 None 이 된다).
   식의 결과는 원래 임시 값이라 복사 → 원본 해제를 건너뛸 수 있다 (문자열이면 malloc · free 한 번씩 덜 함) */
static void env_set_local_take(NovaEnv* env, const char* name, int len, NovaValue* value, int* hint) {
    if (!env || !name || len < 0) {
        nova_free_value(value);
        return;
    }
    int idx = env_find_local_hint(env, name, len, hint);
    if (idx >= 0) {
        NovaValue old = env->values[idx];
        env->values[idx] = *value;
        value->kind = VAL_NONE;
        nova_free_value(&old);
        return;
    }
    env_set_local(env, name, len, *value);
    nova_free_value(value);
}

/* 반복 변수에 숫자 넣기 (for i in range): 칸을 기억해 두고 바로 덮어쓴다 */
static void env_set_number_hint(NovaEnv* env, const char* name, int len, int* hint, double n) {
    int idx = (env && name && len >= 0) ? env_find_local_hint(env, name, len, hint) : -1;
    if (idx >= 0) {
        NovaValue old = env->values[idx];
        env->values[idx] = nova_val_number(n);
        nova_free_value(&old);
        return;
    }
    env_set_local(env, name, len, nova_val_number(n));
}

/* 문자열 값 뒤에 붙이기 (그 값의 버퍼를 늘려서). s += t 는 round_up = 1: 버퍼 크기를 2 의 거듭제곱으로 맞춰 두면
   다음에 붙일 때 같은 크기를 다시 요청하게 되어 realloc 이 대부분 제자리에서 끝난다 (반복해 붙여도 매번 전체 복사 안 함).
   실패하면 0 (칸은 그대로) */
static int string_append_in_place(NovaValue* slot, const char* b, int b_len, int round_up) {
    int a_len = slot->as.string_val.length;
    if (a_len < 0) a_len = 0;
    if (b_len < 0) b_len = 0;
    long total_long = (long)a_len + (long)b_len;
    if (total_long > INT_MAX - 1) return 0;
    size_t need = (size_t)total_long + 1;
    size_t cap = need;
    if (round_up && cap > 32) {
        cap = 64;
        while (cap < need) cap <<= 1;
    }
    char* buf = (char*)realloc(slot->as.string_val.chars, cap);
    if (!buf) return 0;
    if (b_len > 0 && b) memcpy(buf + a_len, b, (size_t)b_len);
    buf[total_long] = '\0';
    slot->as.string_val.chars = buf;
    slot->as.string_val.length = (int)total_long;
    return 1;
}

static int env_get_raw(const NovaEnv* env, const char* name, int len, NovaValue* out) {
    if (!env || !name || len < 0 || !out) return 0;
    const NovaEnv* cur = env;
    while (cur != NULL) {
        int idx = env_find_local(cur, name, len);
        if (idx >= 0) {
            *out = nova_clone_value(cur->values[idx]);
            return 1;
        }
        cur = cur->parent;
    }
    return 0;
}

static int env_get_in_eval(const NovaEvaluator* eval, const NovaEnv* env,
                           const char* name, int len, NovaValue* out) {
    if (!env || !name || len < 0 || !out) return 0;
    if (eval && eval->globals && env != eval->globals &&
        env_is_declared_global(env, name, len)) {
        return env_get_raw(eval->globals, name, len, out);
    }
    return env_get_raw(env, name, len, out);
}

/* 변수 읽기 (env_get_in_eval 과 결과가 같다). 이름을 지난번에 찾은 자리(몇 번째 env 의 몇 번 칸)를
   식 노드에 기억해 두고, 다음에는 그 자리부터 확인한다. 기억한 자리보다 가까운 env 에 같은 이름이 생겼거나
   칸의 이름이 다르면 기억을 버리고 처음부터 찾으므로 결과는 항상 원래 방식과 같다 */
static const NovaValue* env_lookup_var_cached(const NovaEvaluator* eval, const NovaEnv* env, NovaExpr* expr) {
    const char* nm = expr->as.ident.start;
    int nl = expr->as.ident.length;
    if (!env || !nm || nl < 0) return NULL;
    const NovaEnv* start = env;
    if (env->global_count > 0 && eval->globals && env != eval->globals &&
        env_is_declared_global(env, nm, nl)) {
        start = eval->globals;
    }
    int depth = NOVA_HINT_LOAD(&expr->as.ident.cache_depth);
    int slot = NOVA_HINT_LOAD(&expr->as.ident.cache_slot);
    if (depth >= 0 && slot >= 0) {
        const NovaEnv* cur = start;
        int d = 0;
        while (d < depth && cur) {
            if (nova_env_find_name(cur, nm, nl) >= 0) break; /* 더 가까운 곳에 같은 이름 → 기억이 틀림 */
            cur = cur->parent;
            d++;
        }
        if (d == depth && cur && slot < cur->count && cur->name_lens[slot] == nl &&
            memcmp(cur->names[slot], nm, (size_t)nl) == 0) {
            return &cur->values[slot];
        }
    }
    int d = 0;
    for (const NovaEnv* cur = start; cur; cur = cur->parent, d++) {
        int idx = nova_env_find_name(cur, nm, nl);
        if (idx >= 0) {
            NOVA_HINT_STORE(&expr->as.ident.cache_depth, d);
            NOVA_HINT_STORE(&expr->as.ident.cache_slot, idx);
            return &cur->values[idx];
        }
    }
    return NULL;
}

static int env_get_var_cached(const NovaEvaluator* eval, const NovaEnv* env, NovaExpr* expr, NovaValue* out) {
    const NovaValue* v = env_lookup_var_cached(eval, env, expr);
    if (!v) return 0;
    *out = nova_clone_value(*v);
    return 1;
}

/* 읽기만 하는 인자를 복사 없이 빌린다: 변수면 env 칸의 값을 그대로 가리키고 *tmp 는 None 으로 둔다.
   아니면 계산해서 *tmp 에 담고 그것을 가리킨다. 다 쓰면 nova_free_value(tmp) 만 부른다.
   빌린 값은 다른 식을 더 계산하기 전까지만 쓸 것 (식이 그 변수를 바꾸거나 env 를 늘려 칸이 옮겨질 수 있다) */
static const NovaValue* eval_arg_borrow(NovaEvaluator* eval, NovaEnv* env, const NovaExpr* e, NovaValue* tmp) {
    tmp->kind = VAL_NONE;
    if (e && e->kind == EXPR_LITERAL_NUMBER && !eval->had_error) {
        *tmp = nova_val_number(e->as.number_val);
        return tmp;
    }
    if (e && e->kind == EXPR_VAR && !eval->had_error) {
        const NovaValue* v = env_lookup_var_cached(eval, env, (NovaExpr*)e);
        if (v) return v;
    }
    *tmp = eval_expr(eval, env, e);
    return tmp;
}

/* 계산해도 아무것도 바꾸지 않는 식 (상수 · 변수 읽기) */
static int expr_is_pure_leaf(const NovaExpr* e) {
    return e && (e->kind == EXPR_LITERAL_NUMBER || e->kind == EXPR_LITERAL_STRING ||
                 e->kind == EXPR_LITERAL_BOOL || e->kind == EXPR_LITERAL_NONE || e->kind == EXPR_VAR);
}

/* eval_call 이 이름으로 바로 처리하는 내장 함수들 (아래 if 사슬과 같은 목록이어야 한다).
   여기 없는 이름은 if 사슬을 건너뛰고 바로 일반 호출로 간다 */
#define NOVA_BUILTIN_HINT_BASE 10
static const char* const k_call_chain_builtins[] = {
    "print", "type", "str", "num", "reverse", "unique", "sorted", "sort", "min", "max",
    "abs", "floor", "round", "ceil", "count", "find", "repeat", "sum", "len", "push",
    "pop", "clear", "contains", "insert", "index", "remove", "slice", "upper", "lower", "trim",
    "strip", "pad_left", "pad_right", "split", "replace", "join", "starts_with", "ends_with", "range", "xor",
    "__extend", "__update"
};

/* 이름이 목록에 있으면 번호 (1 부터), 없으면 0. 번호는 eval_call_builtin 의 switch 가 쓴다 */
static int is_call_chain_builtin(const char* nm, int nl) {
    for (size_t i = 0; i < sizeof(k_call_chain_builtins) / sizeof(k_call_chain_builtins[0]); i++) {
        const char* b = k_call_chain_builtins[i];
        if (nl > 0 && b[0] != nm[0]) continue;
        if ((int)strlen(b) == nl && strncmp(nm, b, (size_t)nl) == 0) return (int)i + 1;
    }
    return 0;
}

static void runtime_error_typed(NovaEvaluator* eval, int line,
                                const char* type, int code, const char* msg) {
    if (!eval) return;
    eval->had_error = 1;
    eval->caught_error = 1;
    set_last_error_msg(eval, msg);
    set_last_error_type(eval, type ? type : "RuntimeError");
    eval->last_error_code = code;
    if (eval->try_depth <= 0 || eval->aborted) { /* try 안에서 잡힐 오류는 화면에 안 찍는다 (단계 한도는 못 잡으니 찍음) */
        fprintf(stderr, "[line %d] Runtime error: %s\n", line, msg);
    }
}

static void runtime_error(NovaEvaluator* eval, int line, const char* msg) {
    runtime_error_typed(eval, line, "RuntimeError", 1, msg);
}

static void runtime_errorf(NovaEvaluator* eval, int line, const char* fmt, ...) {
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    runtime_error(eval, line, msg);
}

static int values_equal_deep(NovaValue a, NovaValue b);

/* 아주 깊은 리스트 · dict 는 재귀 대신 values_equal_deep 의 반복문으로 비교한다 (C 스택이 안 넘치게) */
#define NOVA_COMPARE_DEPTH_MAX 100
static int values_equal_at(NovaValue a, NovaValue b, int depth) {
    if (a.kind != b.kind) {
        if ((a.kind == VAL_NUMBER && b.kind == VAL_BOOL) ||
            (a.kind == VAL_BOOL && b.kind == VAL_NUMBER)) {
            double na = (a.kind == VAL_NUMBER) ? a.as.number_val : (a.as.bool_val ? 1.0 : 0.0);
            double nb = (b.kind == VAL_NUMBER) ? b.as.number_val : (b.as.bool_val ? 1.0 : 0.0);
            if (isnan(na) || isnan(nb)) return 0;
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
            if (isnan(a.as.number_val) || isnan(b.as.number_val)) return 0;
            return a.as.number_val == b.as.number_val;
        case VAL_STRING:
            return a.as.string_val.length == b.as.string_val.length &&
                   memcmp(a.as.string_val.chars, b.as.string_val.chars, (size_t)a.as.string_val.length) == 0;
        case VAL_LIST: {
            if (a.as.list_val == b.as.list_val) return 1;
            if (!a.as.list_val || !b.as.list_val) return 0;
            if (a.as.list_val->count != b.as.list_val->count) return 0;
            if (depth >= NOVA_COMPARE_DEPTH_MAX) return values_equal_deep(a, b);
            for (int i = 0; i < a.as.list_val->count; i++) {
                if (!values_equal_at(a.as.list_val->items[i], b.as.list_val->items[i], depth + 1)) {
                    return 0;
                }
            }
            return 1;
        }
        case VAL_DICT: {
            if (a.as.dict_val == b.as.dict_val) return 1;
            if (!a.as.dict_val || !b.as.dict_val) return 0;
            if (a.as.dict_val->count != b.as.dict_val->count) return 0;
            if (depth >= NOVA_COMPARE_DEPTH_MAX) return values_equal_deep(a, b);
            for (int i = 0; i < a.as.dict_val->count; i++) {
                NovaValue* bv = nova_dict_get(b.as.dict_val, a.as.dict_val->keys[i]);
                if (!bv || !values_equal_at(a.as.dict_val->values[i], *bv, depth + 1)) return 0;
            }
            return 1;
        }
        case VAL_FUNC:
            return a.as.func_val.decl == b.as.func_val.decl;
        case VAL_NATIVE_FUNC:
            return a.as.native_fn == b.as.native_fn;
        case VAL_CLASS:
            return a.as.class_val == b.as.class_val;
        case VAL_INSTANCE:
            return a.as.instance_val == b.as.instance_val;
        case VAL_BOUND_METHOD:
            return a.as.bound_method_val == b.as.bound_method_val;
    }
    return 0;
}

static int values_equal(NovaValue a, NovaValue b) {
    return values_equal_at(a, b, 0);
}

static int values_equal_deep(NovaValue a, NovaValue b) {
    typedef struct { NovaValue a, b; } Pair;
    size_t cap = 64, n = 0;
    Pair* todo = (Pair*)malloc(cap * sizeof(Pair));
    if (!todo) return 0;
    todo[n].a = a;
    todo[n++].b = b;
    int same = 1;
    while (same && n > 0) {
        Pair p = todo[--n];
        int is_list = p.a.kind == VAL_LIST && p.b.kind == VAL_LIST && p.a.as.list_val && p.b.as.list_val;
        int is_dict = p.a.kind == VAL_DICT && p.b.kind == VAL_DICT && p.a.as.dict_val && p.b.as.dict_val;
        if (!is_list && !is_dict) {
            same = values_equal(p.a, p.b);
            continue;
        }
        if (is_list ? p.a.as.list_val == p.b.as.list_val : p.a.as.dict_val == p.b.as.dict_val) continue;
        int ca = is_list ? p.a.as.list_val->count : p.a.as.dict_val->count;
        int cb = is_list ? p.b.as.list_val->count : p.b.as.dict_val->count;
        if (ca != cb) {
            same = 0;
            break;
        }
        if (n + (size_t)ca > cap) {
            while (cap < n + (size_t)ca) cap *= 2;
            Pair* next = (Pair*)realloc(todo, cap * sizeof(Pair));
            if (!next) {
                same = 0;
                break;
            }
            todo = next;
        }
        for (int i = 0; i < ca; i++) {
            if (is_list) {
                todo[n].a = p.a.as.list_val->items[i];
                todo[n++].b = p.b.as.list_val->items[i];
            } else {
                const NovaValue* bv = nova_dict_get(p.b.as.dict_val, p.a.as.dict_val->keys[i]);
                if (!bv) {
                    same = 0;
                    break;
                }
                todo[n].a = p.a.as.dict_val->values[i];
                todo[n++].b = *bv;
            }
        }
    }
    free(todo);
    return same;
}

static int list_contains_value(const NovaList* list, NovaValue needle) {
    if (!list || list->ref_count <= 0) return 0;
    for (int i = 0; i < list->count; i++) {
        if (values_equal(needle, list->items[i])) {
            return 1;
        }
    }
    return 0;
}

static int list_find_index(const NovaList* list, NovaValue needle) {
    if (!list || list->ref_count <= 0) return -1;
    for (int i = 0; i < list->count; i++) {
        if (values_equal(needle, list->items[i])) {
            return i;
        }
    }
    return -1;
}

static int list_count_value(const NovaList* list, NovaValue needle) {
    if (!list || list->ref_count <= 0) return 0;
    int c = 0;
    for (int i = 0; i < list->count; i++) {
        if (values_equal(needle, list->items[i])) {
            c++;
        }
    }
    return c;
}

static int list_remove_value(NovaList* list, NovaValue needle) {
    int idx = list_find_index(list, needle);
    if (idx < 0) return 0;
    nova_free_value(&list->items[idx]);
    if (idx < list->count - 1) {
        memmove(&list->items[idx], &list->items[idx + 1],
                sizeof(NovaValue) * (size_t)(list->count - 1 - idx));
    }
    list->count--;
    return 1;
}

static NovaList* list_reverse_new(const NovaList* src) {
    if (!src || src->ref_count <= 0) return NULL;
    NovaList* out = nova_list_new(src->count > 0 ? src->count : 0);
    if (!out) return NULL;
    for (int i = src->count - 1; i >= 0; i--) {
        if (!nova_list_append(out, src->items[i])) {
            nova_list_release(out);
            return NULL;
        }
    }
    return out;
}

static NovaList* list_unique_new(const NovaList* src) {
    if (!src || src->ref_count <= 0) return NULL;
    NovaList* out = nova_list_new(src->count > 0 ? src->count : 0);
    if (!out) return NULL;
    for (int i = 0; i < src->count; i++) {
        if (!list_contains_value(out, src->items[i])) {
            if (!nova_list_append(out, src->items[i])) {
                nova_list_release(out);
                return NULL;
            }
        }
    }
    return out;
}

static NovaValue string_reverse_val(const char* chars, int len) {
    if (!chars || len <= 0) {
        return nova_val_string_n("", 0);
    }
    char* buf = (char*)malloc((size_t)len + 1);
    if (!buf) {
        return nova_val_none();
    }
    /* 글자 단위로 뒤집기 (한글이 안 깨지게) */
    int w = len;
    for (int i = 0; i < len;) {
        int cl = nova_utf8_char_len(chars, len, i);
        w -= cl;
        memcpy(buf + w, chars + i, (size_t)cl);
        i += cl;
    }
    buf[len] = '\0';
    NovaValue out;
    memset(&out, 0, sizeof(out));
    out.kind = VAL_STRING;
    out.as.string_val.chars = buf;
    out.as.string_val.length = len;
    return out;
}

static int string_count_bytes(const char* hay, int hay_len, const char* needle, int needle_len) {
    if (!hay || !needle || needle_len <= 0 || hay_len < needle_len) return 0;
    int c = 0;
    for (int i = 0; i <= hay_len - needle_len;) {
        if (memcmp(hay + i, needle, (size_t)needle_len) == 0) {
            c++;
            i += needle_len;
        } else {
            i++;
        }
    }
    return c;
}

static int string_find_bytes(const char* hay, int hay_len, const char* needle, int needle_len) {
    if (!hay || !needle) return -1;
    if (needle_len <= 0) return 0;
    if (hay_len < needle_len) return -1;
    for (int i = 0; i <= hay_len - needle_len; i++) {
        if (memcmp(hay + i, needle, (size_t)needle_len) == 0) {
            return i;
        }
    }
    return -1;
}

static NovaValue string_repeat_val(const char* chars, int len, long count) {
    if (count < 0) {
        return nova_val_none();
    }
    if (count == 0 || !chars || len <= 0) {
        return nova_val_string_n("", 0);
    }
    if (count > LONG_MAX / (long)len) {
        return nova_val_none();
    }
    long total_long = (long)len * count;
    if (total_long < 0 || total_long > INT_MAX) {
        return nova_val_none();
    }
    int total = (int)total_long;
    char* buf = (char*)malloc((size_t)total + 1);
    if (!buf) {
        return nova_val_none();
    }
    for (long i = 0; i < count; i++) {
        memcpy(buf + (size_t)i * (size_t)len, chars, (size_t)len);
    }
    buf[total] = '\0';
    NovaValue out;
    memset(&out, 0, sizeof(out));
    out.kind = VAL_STRING;
    out.as.string_val.chars = buf;
    out.as.string_val.length = total;
    return out;
}

static int parse_nonneg_int_count(double raw, long* out_cnt) {
    if (!isfinite(raw)) return 0;
    long cnt = dbl_to_long_sat(trunc(raw));
    if (fabs(raw - (double)cnt) >= 1e-12 || cnt < 0) {
        return 0;
    }
    *out_cnt = cnt;
    return 1;
}

static void normalize_slice_bounds(long n, long start_raw, long end_raw, int has_end,
                                   long* out_start, long* out_end) {
    long s = start_raw;
    if (s < 0) s += n;
    if (s < 0) s = 0;
    if (s > n) s = n;

    long e = has_end ? end_raw : n;
    if (e < 0) e += n;
    if (e < 0) e = 0;
    if (e > n) e = n;

    if (e < s) e = s;
    *out_start = s;
    *out_end = e;
}

static NovaList* list_slice(const NovaList* src, long start_raw, long end_raw, int has_end) {
    if (!src || src->ref_count <= 0) return NULL;
    long s = 0, e = 0;
    normalize_slice_bounds(src->count, start_raw, end_raw, has_end, &s, &e);
    if (e <= s) {
        return nova_list_new(0);
    }

    int cap = (int)(e - s);
    NovaList* out = nova_list_new(cap);
    if (!out) return NULL;

    for (long i = s; i < e; i++) {
        if (!nova_list_append(out, src->items[i])) {
            nova_list_release(out);
            return NULL;
        }
    }
    return out;
}

/* 문자열 슬라이스: 인덱스는 글자 단위 (한글 등 UTF-8) */
static NovaValue string_slice_val(const char* chars, int len, long start_raw, long end_raw, int has_end) {
    long s = 0, e = 0;
    int nchars = nova_utf8_count(chars, len);
    normalize_slice_bounds(nchars, start_raw, end_raw, has_end, &s, &e);
    if (e <= s) {
        return nova_val_string_n("", 0);
    }
    int bs = nova_utf8_offset(chars, len, (int)s);
    int be = nova_utf8_offset(chars, len, (int)e);
    const char* base = chars ? (chars + bs) : "";
    return nova_val_string_n(base, be - bs);
}

static NovaValue string_case_val(const char* chars, int len, int to_upper) {
    NovaValue out = nova_val_string_n(chars, len);
    if (out.kind != VAL_STRING || !out.as.string_val.chars) {
        return out;
    }
    for (int i = 0; i < out.as.string_val.length; i++) {
        unsigned char c = (unsigned char)out.as.string_val.chars[i];
        out.as.string_val.chars[i] = to_upper ? (char)toupper(c) : (char)tolower(c);
    }
    return out;
}

static NovaValue string_trim_val(const char* chars, int len) {
    if (!chars || len <= 0) {
        return nova_val_string_n("", 0);
    }
    int start = 0;
    int end = len;
    while (start < end && isspace((unsigned char)chars[start])) {
        start++;
    }
    while (end > start && isspace((unsigned char)chars[end - 1])) {
        end--;
    }
    return nova_val_string_n(chars + start, end - start);
}

static int utf8_char_in_set(const char* set, int set_len, const char* chars, int char_len) {
    for (int i = 0; i < set_len;) {
        int set_char_len = nova_utf8_char_len(set, set_len, i);
        if (set_char_len == char_len &&
            memcmp(set + i, chars, (size_t)char_len) == 0) {
            return 1;
        }
        i += set_char_len;
    }
    return 0;
}

static NovaValue string_strip_chars_val(const char* chars, int len,
                                        const char* strip_chars, int strip_len) {
    if (!chars || len <= 0) return nova_val_string_n("", 0);
    int start = 0;
    int end = len;
    while (start < end) {
        int char_len = nova_utf8_char_len(chars, len, start);
        int strip = strip_chars
            ? utf8_char_in_set(strip_chars, strip_len, chars + start, char_len)
            : (char_len == 1 && isspace((unsigned char)chars[start]));
        if (!strip) break;
        start += char_len;
    }
    while (end > start) {
        int char_start = end - 1;
        while (char_start > start &&
               ((unsigned char)chars[char_start] & 0xC0) == 0x80) {
            char_start--;
        }
        int char_len = end - char_start;
        int strip = strip_chars
            ? utf8_char_in_set(strip_chars, strip_len, chars + char_start, char_len)
            : (char_len == 1 && isspace((unsigned char)chars[char_start]));
        if (!strip) break;
        end = char_start;
    }
    return nova_val_string_n(chars + start, end - start);
}

static int normalize_string_search_bound(NovaEvaluator* eval, int line, NovaValue value,
                                         int has_value, int char_count,
                                         int default_value, int* out) {
    if (!has_value) {
        *out = default_value;
        return 1;
    }
    if (value.kind != VAL_NUMBER || !isfinite(value.as.number_val) ||
        trunc(value.as.number_val) != value.as.number_val) {
        runtime_error(eval, line, "String search bounds must be finite integers");
        return 0;
    }
    double raw = value.as.number_val;
    if (raw < 0) {
        *out = raw <= -(double)char_count ? 0 : char_count + (int)raw;
    } else {
        *out = raw >= (double)char_count ? char_count : (int)raw;
    }
    return 1;
}

static NovaValue string_pad_val(const char* chars, int len, int width,
                                const char* fill, int fill_len, int left) {
    int char_count = nova_utf8_count(chars, len);
    if (width <= char_count) return nova_val_string_n(chars, len);
    int fill_chars = nova_utf8_count(fill, fill_len);
    if (fill_chars != 1) return nova_val_none();
    int pad_count = width - char_count;
    if (fill_len > 0 && pad_count > (INT_MAX - len) / fill_len) return nova_val_none();
    int total_len = len + pad_count * fill_len;
    char* out_chars = (char*)malloc((size_t)total_len + 1);
    if (!out_chars) return nova_val_none();
    int pad_bytes = pad_count * fill_len;
    if (left) {
        for (int i = 0; i < pad_count; i++) {
            memcpy(out_chars + i * fill_len, fill, (size_t)fill_len);
        }
        if (len > 0) memcpy(out_chars + pad_bytes, chars, (size_t)len);
    } else {
        if (len > 0) memcpy(out_chars, chars, (size_t)len);
        for (int i = 0; i < pad_count; i++) {
            memcpy(out_chars + len + i * fill_len, fill, (size_t)fill_len);
        }
    }
    out_chars[total_len] = '\0';
    NovaValue out;
    memset(&out, 0, sizeof(out));
    out.kind = VAL_STRING;
    out.as.string_val.chars = out_chars;
    out.as.string_val.length = total_len;
    return out;
}

/* split(글) : 빈칸 (띄어쓰기 · 탭 · 줄바꿈) 으로 나누고 빈 조각은 버린다 (Python 과 같음) */
static NovaList* string_split_spaces(const char* s, int len) {
    NovaList* list = nova_list_new(4);
    int i = 0;
    while (list && i < len) {
        while (i < len && strchr(" \t\n\r\f\v", s[i]) && s[i]) i++;
        int start = i;
        while (i < len && !(s[i] && strchr(" \t\n\r\f\v", s[i]))) i++;
        if (i > start) {
            NovaValue part = nova_val_string_n(s + start, i - start);
            int ok = nova_list_append(list, part);
            nova_free_value(&part);
            if (!ok) {
                nova_list_release(list);
                return NULL;
            }
        }
    }
    return list;
}

/* max_split < 0 이면 끝까지 */
static NovaList* string_split_list(const char* src, int src_len, const char* sep, int sep_len, int max_split) {
    NovaList* list = nova_list_new(4);
    if (!list) return NULL;

    const char* s = src ? src : "";
    if (sep_len <= 0) {
        for (int i = 0, cl = 1; i < src_len; i += cl) {
            cl = nova_utf8_char_len(s, src_len, i); /* 글자 단위 (한글을 바이트로 쪼개지 않게) */
            NovaValue part = nova_val_string_n(s + i, cl);
            if (!nova_list_append(list, part)) {
                nova_free_value(&part);
                nova_list_release(list);
                return NULL;
            }
            nova_free_value(&part);
        }
        return list;
    }

    int pos = 0;
    while (pos <= src_len) {
        int found = -1;
        for (int i = pos; max_split != 0 && i <= src_len - sep_len; i++) {
            if (memcmp(s + i, sep, (size_t)sep_len) == 0) {
                if (max_split > 0) max_split--;
                found = i;
                break;
            }
        }
        if (found < 0) {
            NovaValue part = nova_val_string_n(s + pos, src_len - pos);
            if (!nova_list_append(list, part)) {
                nova_free_value(&part);
                nova_list_release(list);
                return NULL;
            }
            nova_free_value(&part);
            break;
        }
        NovaValue part = nova_val_string_n(s + pos, found - pos);
        if (!nova_list_append(list, part)) {
            nova_free_value(&part);
            nova_list_release(list);
            return NULL;
        }
        nova_free_value(&part);
        pos = found + sep_len;
    }

    return list;
}

static int string_contains_bytes(const char* hay, int hay_len, const char* needle, int needle_len) {
    if (needle_len <= 0) return 1;
    if (!hay || !needle || hay_len < needle_len) return 0;
    for (int i = 0; i <= hay_len - needle_len; i++) {
        if (memcmp(hay + i, needle, (size_t)needle_len) == 0) {
            return 1;
        }
    }
    return 0;
}

static int string_starts_with_bytes(const char* s, int s_len, const char* prefix, int p_len) {
    if (p_len <= 0) return 1;
    if (!s || !prefix || s_len < p_len) return 0;
    return memcmp(s, prefix, (size_t)p_len) == 0;
}

static int string_ends_with_bytes(const char* s, int s_len, const char* suffix, int suf_len) {
    if (suf_len <= 0) return 1;
    if (!s || !suffix || s_len < suf_len) return 0;
    return memcmp(s + (s_len - suf_len), suffix, (size_t)suf_len) == 0;
}

static NovaValue string_replace_val(const char* src, int src_len,
                                   const char* old_s, int old_len,
                                   const char* new_s, int new_len) {
    const char* s = src ? src : "";
    if (old_len <= 0) {
        return nova_val_string_n(s, src_len);
    }

    int count = 0;
    for (int i = 0; i <= src_len - old_len;) {
        if (memcmp(s + i, old_s ? old_s : "", (size_t)old_len) == 0) {
            count++;
            i += old_len;
        } else {
            i++;
        }
    }

    if (count == 0) {
        return nova_val_string_n(s, src_len);
    }

    long out_len_long = (long)src_len + (long)count * ((long)new_len - (long)old_len);
    if (out_len_long < 0 || out_len_long > INT_MAX) {
        return nova_val_none();
    }
    int out_len = (int)out_len_long;
    char* buf = (char*)malloc((size_t)out_len + 1);
    if (!buf) {
        return nova_val_none();
    }

    int w = 0;
    for (int i = 0; i < src_len;) {
        if (i <= src_len - old_len && memcmp(s + i, old_s ? old_s : "", (size_t)old_len) == 0) {
            if (new_len > 0 && new_s) {
                memcpy(buf + w, new_s, (size_t)new_len);
                w += new_len;
            }
            i += old_len;
        } else {
            buf[w++] = s[i++];
        }
    }
    buf[w] = '\0';

    NovaValue out;
    memset(&out, 0, sizeof(out));
    out.kind = VAL_STRING;
    out.as.string_val.chars = buf;
    out.as.string_val.length = w;
    return out;
}

static char* value_to_cstr_alloc(NovaValue v, int* out_len) {
    return value_to_text(v, 0, out_len);
}

static NovaValue list_join_val(const NovaList* list, const char* sep, int sep_len) {
    if (!list || list->ref_count <= 0) return nova_val_none();
    if (list->count == 0) return nova_val_string_n("", 0);

    int n = list->count;
    char** pieces = (char**)calloc((size_t)n, sizeof(char*));
    int* piece_lens = (int*)calloc((size_t)n, sizeof(int));
    if (!pieces || !piece_lens) {
        free(pieces);
        free(piece_lens);
        return nova_val_none();
    }

    long total = 0;
    int ok = 1;
    for (int i = 0; i < n; i++) {
        int plen = 0;
        char* p = value_to_cstr_alloc(list->items[i], &plen);
        if (!p) {
            ok = 0;
            break;
        }
        pieces[i] = p;
        piece_lens[i] = plen;
        total += plen;
        if (i > 0 && sep_len > 0) {
            total += sep_len;
        }
        if (total > INT_MAX) {
            ok = 0;
            break;
        }
    }

    NovaValue res = nova_val_none();
    if (ok) {
        char* buf = (char*)malloc((size_t)total + 1);
        if (buf) {
            int pos = 0;
            for (int i = 0; i < n; i++) {
                if (i > 0 && sep_len > 0 && sep) {
                    memcpy(buf + pos, sep, (size_t)sep_len);
                    pos += sep_len;
                }
                if (piece_lens[i] > 0) {
                    memcpy(buf + pos, pieces[i], (size_t)piece_lens[i]);
                    pos += piece_lens[i];
                }
            }
            buf[pos] = '\0';
            res.kind = VAL_STRING;
            res.as.string_val.chars = buf;
            res.as.string_val.length = pos;
        }
    }

    for (int i = 0; i < n; i++) {
        free(pieces[i]);
    }
    free(pieces);
    free(piece_lens);
    return res;
}

static const char* type_name_of_value(NovaValue v) {
    switch (v.kind) {
        case VAL_NONE: return "none";
        case VAL_BOOL: return "bool";
        case VAL_NUMBER: return "number";
        case VAL_STRING: return "string";
        case VAL_LIST: return "list";
        case VAL_FUNC:
        case VAL_NATIVE_FUNC:
        case VAL_BOUND_METHOD: return "func";
        case VAL_CLASS: return "class";
        case VAL_INSTANCE: return "instance";
        case VAL_DICT: return "dict";
    }
    return "none";
}

static int eval_cmp_step(NovaEvaluator* eval, NovaTokenType op,
                         NovaValue left, NovaValue right, int line, int* out_bool) {
    if (op == TOK_EQ) {
        *out_bool = values_equal(left, right);
        return 1;
    }
    if (op == TOK_NEQ) {
        *out_bool = !values_equal(left, right);
        return 1;
    }
    if (op == TOK_IN) {
        if (right.kind == VAL_LIST) {
            *out_bool = list_contains_value(right.as.list_val, left);
            return 1;
        }
        if (right.kind == VAL_DICT) {
            *out_bool = nova_dict_find(right.as.dict_val, left) >= 0;
            return 1;
        }
        if (right.kind == VAL_STRING) {
            if (left.kind != VAL_STRING) {
                runtime_error(eval, line, "'in' on a string requires a string left operand");
                return 0;
            }
            *out_bool = string_contains_bytes(
                right.as.string_val.chars, right.as.string_val.length,
                left.as.string_val.chars, left.as.string_val.length);
            return 1;
        }
        runtime_error(eval, line, "'in' requires a list, dict or string on the right");
        return 0;
    }
    if (op == TOK_NOT) { /* 'not in' */
        if (right.kind == VAL_LIST) {
            *out_bool = !list_contains_value(right.as.list_val, left);
            return 1;
        }
        if (right.kind == VAL_DICT) {
            *out_bool = nova_dict_find(right.as.dict_val, left) < 0;
            return 1;
        }
        if (right.kind == VAL_STRING) {
            if (left.kind != VAL_STRING) {
                runtime_error(eval, line, "'not in' on a string requires a string left operand");
                return 0;
            }
            *out_bool = !string_contains_bytes(
                right.as.string_val.chars, right.as.string_val.length,
                left.as.string_val.chars, left.as.string_val.length);
            return 1;
        }
        runtime_error(eval, line, "'not in' requires a list, dict or string on the right");
        return 0;
    }
    if (op == TOK_LT || op == TOK_LTE || op == TOK_GT || op == TOK_GTE) {
        if (left.kind != VAL_NUMBER || right.kind != VAL_NUMBER) {
            int c = 0;
            if (compare_sortable_values(left, right, &c)) {
                *out_bool = op == TOK_LT ? c < 0 : op == TOK_LTE ? c <= 0 : op == TOK_GT ? c > 0 : c >= 0;
                return 1;
            }
            runtime_error(eval, line, "Comparison requires two numbers, strings or lists");
            return 0;
        }
        double a = left.as.number_val;
        double b = right.as.number_val;
        if (isnan(a) || isnan(b)) {
            *out_bool = 0;
        } else if (op == TOK_LT) {
            *out_bool = (a < b);
        } else if (op == TOK_LTE) {
            *out_bool = (a <= b);
        } else if (op == TOK_GT) {
            *out_bool = (a > b);
        } else {
            *out_bool = (a >= b);
        }
        return 1;
    }
    runtime_error(eval, line, "Unsupported comparison operator");
    return 0;
}

static NovaValue eval_chained_cmp(NovaEvaluator* eval, NovaEnv* env, const NovaExpr* expr) {
    int n = expr->as.chained_cmp.count;
    if (n < 2) {
        return nova_val_bool(1);
    }

    NovaValue cur = eval_expr(eval, env, expr->as.chained_cmp.operands[0]);
    if (eval->had_error) {
        nova_free_value(&cur);
        return nova_val_none();
    }

    int all_true = 1;
    for (int i = 0; i < n - 1; i++) {
        NovaValue next = eval_expr(eval, env, expr->as.chained_cmp.operands[i + 1]);
        if (eval->had_error) {
            nova_free_value(&next);
            nova_free_value(&cur);
            return nova_val_none();
        }

        int step_ok = 0;
        int ok = eval_cmp_step(eval, expr->as.chained_cmp.ops[i], cur, next, expr->line, &step_ok);
        nova_free_value(&cur);
        cur = next;

        if (!ok || eval->had_error) {
            nova_free_value(&cur);
            return nova_val_none();
        }
        if (!step_ok) {
            all_true = 0;
            break;
        }
    }

    nova_free_value(&cur);
    return nova_val_bool(all_true);
}

/* 이항 연산의 피연산자: 숫자 상수는 eval_expr 를 거치지 않고 바로 */
static inline NovaValue eval_operand(NovaEvaluator* eval, NovaEnv* env, const NovaExpr* e) {
    if (e && e->kind == EXPR_LITERAL_NUMBER && !eval->had_error) return nova_val_number(e->as.number_val);
    return eval_expr(eval, env, e);
}

/* 숫자끼리가 아닌 이항 연산 (문자열 · 리스트 · 비교 · 비트 연산 · 오류). 덜 쓰는 길을 따로 떼어
   eval_binary 를 작게 유지한다. left 와 *right_tmp 는 여기서 놓는다 (rp 는 right_tmp 나 변수를 가리킨다) */
static NOVA_NOINLINE NovaValue eval_binary_slow(NovaEvaluator* eval, int line, NovaTokenType op,
                                                NovaValue left, const NovaValue* rp, NovaValue* right_tmp);

/* a is b: 객체 · 클래스는 같은 것인지, 나머지 (None · 참거짓 · 숫자 · 문자열 · 리스트 …) 는 종류와 값이 같은지.
   리스트 · dict 는 NOVA 에서 값처럼 복사되므로 '같은 것' 이 따로 없다 */
static int values_same(NovaValue a, NovaValue b) {
    if (a.kind != b.kind) return 0;
    if (a.kind == VAL_INSTANCE) return a.as.instance_val == b.as.instance_val;
    if (a.kind == VAL_CLASS) return a.as.class_val == b.as.class_val;
    return values_equal(a, b);
}

/* 숫자 연산 빠른 길은 eval_expr 안에 펼쳐 넣는다 (함수 호출 비용이 연산보다 크다) */
static NOVA_ALWAYS_INLINE NovaValue eval_binary(NovaEvaluator* eval, NovaEnv* env, const NovaExpr* expr) {
    NovaTokenType op = expr->as.binary.op;

    if (op == TOK_AND) {
        NovaValue left = eval_expr(eval, env, expr->as.binary.left);
        if (eval->had_error || !is_truthy(left)) {
            return left;
        }
        nova_free_value(&left);
        return eval_expr(eval, env, expr->as.binary.right);
    }
    if (op == TOK_OR) {
        NovaValue left = eval_expr(eval, env, expr->as.binary.left);
        if (eval->had_error || is_truthy(left)) {
            return left;
        }
        nova_free_value(&left);
        return eval_expr(eval, env, expr->as.binary.right);
    }

    NovaValue left = eval_operand(eval, env, expr->as.binary.left);
    if (eval->had_error) {
        nova_free_value(&left);
        return nova_val_none();
    }

    /* 오른쪽은 읽기만 하고 바로 쓰므로 변수면 복사하지 않고 빌린다 (right_tmp 만 해제) */
    NovaValue right_tmp;
    const NovaValue* rp = eval_arg_borrow(eval, env, expr->as.binary.right, &right_tmp);
    if (eval->had_error) {
        nova_free_value(&right_tmp);
        nova_free_value(&left);
        return nova_val_none();
    }

    /* 빠른 길: 숫자 + 숫자. 숫자는 해제할 것이 없어서 바로 돌려준다.
       0 으로 나누기 같은 오류는 아래 원래 길에서 처리 */
    if (left.kind == VAL_NUMBER && rp->kind == VAL_NUMBER) {
        double a = left.as.number_val;
        double b = rp->as.number_val;
        switch (op) {
            case TOK_PLUS:  return nova_val_number(a + b);
            case TOK_MINUS: return nova_val_number(a - b);
            case TOK_STAR:  return nova_val_number(a * b);
            case TOK_SLASH:
                if (b != 0.0) return nova_val_number(a / b);
                break;
            case TOK_DSLASH:
                if (b != 0.0) return nova_val_number(floor(a / b));
                break;
            case TOK_PERCENT:
                if (b != 0.0) return nova_val_number(nova_mod(a, b));
                break;
            /* NaN 과 비교하면 C 의 비교도 거짓 (!= 는 참) → 아래 원래 길과 같다 */
            case TOK_LT:  return nova_val_bool(a < b);
            case TOK_LTE: return nova_val_bool(a <= b);
            case TOK_GT:  return nova_val_bool(a > b);
            case TOK_GTE: return nova_val_bool(a >= b);
            case TOK_EQ:  return nova_val_bool(a == b);
            case TOK_NEQ: return nova_val_bool(a != b);
            default: break;
        }
    }

    return eval_binary_slow(eval, expr->line, op, left, rp, &right_tmp);
}

static NOVA_NOINLINE NovaValue eval_binary_slow(NovaEvaluator* eval, int line, NovaTokenType op,
                                                NovaValue left, const NovaValue* rp, NovaValue* right_tmp) {
    NovaValue res = nova_val_none();

    if (op == TOK_IS) {
        res = nova_val_bool(values_same(left, *rp));
    } else if (op == TOK_EQ) {
        res = nova_val_bool(values_equal(left, *rp));
    } else if (op == TOK_NEQ) {
        res = nova_val_bool(!values_equal(left, *rp));
    } else if (op == TOK_IN) {
        if (rp->kind == VAL_LIST) {
            res = nova_val_bool(list_contains_value(rp->as.list_val, left));
        } else if (rp->kind == VAL_DICT) {
            res = nova_val_bool(nova_dict_find(rp->as.dict_val, left) >= 0);
        } else if (rp->kind == VAL_STRING) {
            if (left.kind != VAL_STRING) {
                runtime_error(eval, line, "'in' on a string requires a string left operand");
            } else {
                int found = string_contains_bytes(
                    rp->as.string_val.chars, rp->as.string_val.length,
                    left.as.string_val.chars, left.as.string_val.length);
                res = nova_val_bool(found);
            }
        } else {
            runtime_error(eval, line, "'in' requires a list, dict or string on the right");
        }
    } else if (op == TOK_LT || op == TOK_LTE || op == TOK_GT || op == TOK_GTE) {
        if (left.kind == VAL_NUMBER && rp->kind == VAL_NUMBER) {
            double a = left.as.number_val;
            double b = rp->as.number_val;
            if (isnan(a) || isnan(b)) {
                res = nova_val_bool(0);
            } else if (op == TOK_LT) res = nova_val_bool(a < b);
            else if (op == TOK_LTE) res = nova_val_bool(a <= b);
            else if (op == TOK_GT) res = nova_val_bool(a > b);
            else res = nova_val_bool(a >= b);
        } else {
            /* 문자열 · 리스트도 비교 ("a" < "b", [1, 2] < [1, 3]) */
            int c = 0;
            if (compare_sortable_values(left, *rp, &c)) {
                res = nova_val_bool(op == TOK_LT ? c < 0 : op == TOK_LTE ? c <= 0 : op == TOK_GT ? c > 0 : c >= 0);
            } else {
                runtime_error(eval, line, "Comparison requires two numbers, strings or lists");
            }
        }
    } else if (op == TOK_AMP || op == TOK_PIPE || op == TOK_SHL || op == TOK_SHR) {
        /* 비트 연산: 정수로 바꿔서 */
        if (left.kind != VAL_NUMBER || rp->kind != VAL_NUMBER ||
            !isfinite(left.as.number_val) || !isfinite(rp->as.number_val)) {
            runtime_error(eval, line, "Bitwise operators require numbers");
        } else if (!double_fits_i64(left.as.number_val) || !double_fits_i64(rp->as.number_val)) {
            /* long long 범위를 넘는 실수를 정수로 바꾸면 C 에서 정의되지 않은 동작이라 오류로 막는다 */
            runtime_error(eval, line, "Bitwise operand is too large");
        } else {
            long long a = (long long)left.as.number_val, b = (long long)rp->as.number_val;
            if ((op == TOK_SHL || op == TOK_SHR) && (b < 0 || b > 62)) {
                runtime_error(eval, line, "Shift count must be 0..62");
            } else {
                long long r = op == TOK_AMP ? (a & b) : op == TOK_PIPE ? (a | b)
                            : op == TOK_SHL ? (long long)((unsigned long long)a << b) : (a >> b);
                res = nova_val_number((double)r);
            }
        }
    } else if (op == TOK_PLUS) {
        if (left.kind == VAL_NUMBER && rp->kind == VAL_NUMBER) {
            res = nova_val_number(left.as.number_val + rp->as.number_val);
        } else if (left.kind == VAL_STRING && rp->kind == VAL_STRING) {
            /* 왼쪽은 이 식만 쓰는 임시 값이라 그 버퍼를 늘려 오른쪽을 붙인다 (새로 할당 · 복사 · 해제 안 함) */
            if (string_append_in_place(&left, rp->as.string_val.chars, rp->as.string_val.length, 0)) {
                res = left;
                left.kind = VAL_NONE;
            } else {
                runtime_error(eval, line, "Failed to concatenate strings");
            }
        } else if (left.kind == VAL_LIST && rp->kind == VAL_LIST) {
            NovaList* joined = list_concat_new(left.as.list_val, rp->as.list_val);
            if (!joined) {
                runtime_error(eval, line, "Failed to concatenate lists");
            } else {
                res = nova_val_list_take(joined);
            }
        } else {
            int text = left.kind == VAL_STRING || rp->kind == VAL_STRING;
            runtime_errorf(eval, line, "Invalid operands for '+': %s and %s%s", type_name_of_value(left),
                           type_name_of_value(*rp), text ? " (use str(value) or an f-string to build text)" : "");
        }
    } else if (op == TOK_STAR) {
        if (left.kind == VAL_NUMBER && rp->kind == VAL_NUMBER) {
            res = nova_val_number(left.as.number_val * rp->as.number_val);
        } else if (left.kind == VAL_LIST && rp->kind == VAL_NUMBER) {
            long cnt = 0;
            if (!parse_nonneg_int_count(rp->as.number_val, &cnt)) {
                runtime_error(eval, line, "List repetition count must be a non-negative integer");
            } else {
                NovaList* rep = list_repeat_new(left.as.list_val, cnt);
                if (!rep) runtime_error(eval, line, "Failed to repeat list");
                else res = nova_val_list_take(rep);
            }
        } else if (left.kind == VAL_NUMBER && rp->kind == VAL_LIST) {
            long cnt = 0;
            if (!parse_nonneg_int_count(left.as.number_val, &cnt)) {
                runtime_error(eval, line, "List repetition count must be a non-negative integer");
            } else {
                NovaList* rep = list_repeat_new(rp->as.list_val, cnt);
                if (!rep) runtime_error(eval, line, "Failed to repeat list");
                else res = nova_val_list_take(rep);
            }
        } else if (left.kind == VAL_STRING && rp->kind == VAL_NUMBER) {
            long cnt = 0;
            if (!parse_nonneg_int_count(rp->as.number_val, &cnt)) {
                runtime_error(eval, line, "String repetition count must be a non-negative integer");
            } else {
                res = string_repeat_val(left.as.string_val.chars, left.as.string_val.length, cnt);
                if (res.kind != VAL_STRING) {
                    runtime_error(eval, line, "Failed to repeat string");
                }
            }
        } else if (left.kind == VAL_NUMBER && rp->kind == VAL_STRING) {
            long cnt = 0;
            if (!parse_nonneg_int_count(left.as.number_val, &cnt)) {
                runtime_error(eval, line, "String repetition count must be a non-negative integer");
            } else {
                res = string_repeat_val(rp->as.string_val.chars, rp->as.string_val.length, cnt);
                if (res.kind != VAL_STRING) {
                    runtime_error(eval, line, "Failed to repeat string");
                }
            }
        } else {
            runtime_error(eval, line, "Invalid operands for '*'");
        }
    } else if (op == TOK_MINUS || op == TOK_SLASH || op == TOK_DSLASH ||
               op == TOK_PERCENT || op == TOK_CARET) {
        if (left.kind != VAL_NUMBER || rp->kind != VAL_NUMBER) {
            runtime_error(eval, line, "Arithmetic operator requires numbers");
        } else {
            double a = left.as.number_val;
            double b = rp->as.number_val;
            if (op == TOK_MINUS) {
                res = nova_val_number(a - b);
            } else if (op == TOK_SLASH) {
                if (b == 0.0) runtime_error(eval, line, "Division by zero");
                else res = nova_val_number(a / b);
            } else if (op == TOK_DSLASH) {
                if (b == 0.0) runtime_error(eval, line, "Floor division by zero");
                else res = nova_val_number(floor(a / b));
            } else if (op == TOK_PERCENT) {
                if (b == 0.0) runtime_error(eval, line, "Modulo by zero");
                else res = nova_val_number(nova_mod(a, b));
            } else if (op == TOK_CARET) {
                res = nova_val_number(pow(a, b));
            }
        }
    } else {
        runtime_error(eval, line, "Unsupported binary operator");
    }

    nova_free_value(&left);
    nova_free_value(right_tmp);
    return res;
}

static int find_param_index(const char* const* params, const int* param_lens,
                            int param_count, const char* name, int name_len) {
    if (!params || !param_lens || !name || name_len <= 0) return -1;
    for (int i = 0; i < param_count; i++) {
        if (param_lens[i] == name_len &&
            params[i] &&
            memcmp(params[i], name, (size_t)name_len) == 0) {
            return i;
        }
    }
    return -1;
}

static NovaValue call_value_kw_impl(NovaEvaluator* eval, NovaValue callee,
                                    int argc, const NovaValue* argv,
                                    NovaValue* steal_argv,
                                    const char* const* arg_names,
                                    const int* arg_name_lens,
                                    int line);

/* 함수 호출 env 재사용: 호출이 끝났을 때 아무도 env 를 붙잡지 않았으면(클로저로 안 나감)
   해제하지 않고 비워서 모아 두었다가 다음 호출에 다시 쓴다 → 호출마다 malloc/free 를 안 한다.
   evaluator 마다 따로 두어서 여러 evaluator 를 다른 스레드에서 돌려도 안전하다 */
#define NOVA_ENV_CACHE_MAX 64
#define NOVA_ENV_CACHE_MAX_CAPACITY 64 /* 변수가 아주 많았던 env 는 메모리를 붙잡지 않게 그냥 해제 */
typedef struct {
    NovaEnv* items[NOVA_ENV_CACHE_MAX];
    int count;
} NovaEnvCache;

static NovaEnv* call_env_acquire(NovaEvaluator* eval, NovaEnv* parent) {
    NovaEnvCache* cache = (NovaEnvCache*)eval->env_cache;
    if (cache && cache->count > 0) {
        NovaEnv* env = cache->items[--cache->count];
        nova_env_reuse(env, parent);
        return env;
    }
    if (parent) nova_heap_maybe_collect(parent->heap); /* env 가 자꾸 새로 필요하면 클로저가 쌓이는 중 */
    return nova_env_new(parent);
}

static void call_env_finish(NovaEvaluator* eval, NovaEnv* env) {
    if (!env) return;
    if (env->ref_count == 1 && !env->is_evaluator_root &&
        env->capacity <= NOVA_ENV_CACHE_MAX_CAPACITY) {
        NovaEnvCache* cache = (NovaEnvCache*)eval->env_cache;
        if (!cache) {
            cache = (NovaEnvCache*)calloc(1, sizeof(NovaEnvCache));
            eval->env_cache = cache;
        }
        if (cache && cache->count < NOVA_ENV_CACHE_MAX) {
            nova_env_recycle(env);
            cache->items[cache->count++] = env;
            return;
        }
    }
    /* 아직 누가 붙잡고 있으면: 그게 이 env 안에 담긴 클로저뿐인지 (리스트 · dict · 객체 안 포함) 한 번 본다 */
    if (env->ref_count > 1 && !env->is_evaluator_root) nova_env_try_break_cycle_deep(env);
    nova_env_release(env);
}

static void env_cache_free(NovaEvaluator* eval) {
    NovaEnvCache* cache = (NovaEnvCache*)eval->env_cache;
    if (!cache) return;
    eval->env_cache = NULL;
    for (int i = 0; i < cache->count; i++) nova_env_release(cache->items[i]);
    free(cache);
}

/* 재귀가 너무 깊으면 C 스택이 넘쳐 호스트(게임)까지 죽는다 → 그 전에 NOVA 오류로 멈춘다.
   호출 경로마다 스택을 쓰는 양이 달라서(2KB ~ 10KB) 호출 횟수 대신 실제로 쓴 스택 크기로 막는다.
   기본 512KB: 윈도우 기본 스레드 스택(1MB)의 절반이라 호스트 몫이 남는다.
   호스트가 스택을 키웠으면 컴파일 때 -DNOVA_MAX_STACK_BYTES=... 로 올릴 수 있다 */
#ifndef NOVA_MAX_STACK_BYTES
#if defined(__SANITIZE_ADDRESS__)
#define NOVA_MAX_STACK_BYTES (4 * 1024 * 1024) /* ASan 빌드는 프레임이 훨씬 커서 (테스트용, 메인 스레드 8MB) */
#else
#define NOVA_MAX_STACK_BYTES (512 * 1024)
#endif
#endif
/* 실행 중에 바꿀 수 있는 한도 (nova_host_set_max_stack). 모든 evaluator 가 같이 쓴다: 스레드를 만들기 전에 정한다 */
static ptrdiff_t nova_max_stack_bytes = NOVA_MAX_STACK_BYTES;

void nova_set_max_stack_bytes(size_t bytes) {
    if (bytes < 64 * 1024) bytes = 64 * 1024;
    if (bytes > (size_t)1024 * 1024 * 1024) bytes = (size_t)1024 * 1024 * 1024;
    nova_max_stack_bytes = (ptrdiff_t)bytes;
}

#ifndef NOVA_MAX_RANGE_ITEMS
#define NOVA_MAX_RANGE_ITEMS 10000000L
#endif
#ifndef NOVA_MAX_CALL_DEPTH
#define NOVA_MAX_CALL_DEPTH 1000
#endif

static NovaValue call_value_checked(NovaEvaluator* eval, NovaValue callee,
                                    int argc, const NovaValue* argv,
                                    NovaValue* steal_argv,
                                    const char* const* arg_names,
                                    const int* arg_name_lens,
                                    int line);

NovaValue nova_call_value_kw(NovaEvaluator* eval, NovaValue callee,
                             int argc, const NovaValue* argv,
                             const char* const* arg_names,
                             const int* arg_name_lens,
                             int line) {
    return call_value_checked(eval, callee, argc, argv, NULL, arg_names, arg_name_lens, line);
}

/* steal_argv 가 있으면 (argv 와 같은 배열) 인자 값을 복사하지 않고 가져간다. 가져간 칸은 None 이 된다 */
static NovaValue call_value_checked(NovaEvaluator* eval, NovaValue callee,
                                    int argc, const NovaValue* argv,
                                    NovaValue* steal_argv,
                                    const char* const* arg_names,
                                    const int* arg_name_lens,
                                    int line) {
    /* 지역 변수 주소 대신 프레임 주소: ASan 은 지역 변수를 가짜 스택(힙)에 두기도 해서 */
#if defined(_MSC_VER)
    const char* here = (const char*)_AddressOfReturnAddress();
#else
    const char* here = (const char*)__builtin_frame_address(0);
#endif
    if (eval->call_depth == 0 || !eval->stack_base) {
        eval->stack_base = here;
    }
    ptrdiff_t used = eval->stack_base - here;
    if (used < 0) used = -used; /* 스택이 위로 자라는 환경도 */
    if (eval->call_depth >= NOVA_MAX_CALL_DEPTH || used > nova_max_stack_bytes) {
        runtime_error(eval, line, "Maximum recursion depth exceeded");
        return nova_val_none();
    }
    eval->call_depth++;
    NovaValue r = call_value_kw_impl(eval, callee, argc, argv, steal_argv, arg_names, arg_name_lens, line);
    eval->call_depth--;
    if (eval->call_depth == 0) eval->stack_base = NULL;
    return r;
}

static NovaValue call_value_kw_impl(NovaEvaluator* eval, NovaValue callee,
                                    int argc, const NovaValue* argv,
                                    NovaValue* steal_argv,
                                    const char* const* arg_names,
                                    const int* arg_name_lens,
                                    int line) {
    if (!eval || eval->had_error) {
        return nova_val_none();
    }

    /* Class instantiation: ClassName(...) */
    if (callee.kind == VAL_CLASS) {
        NovaClass* cls = callee.as.class_val;
        if (!cls) {
            runtime_error(eval, line, "Invalid class value");
            return nova_val_none();
        }
        NovaValue inst_val = make_instance_value(cls);
        if (inst_val.kind != VAL_INSTANCE) {
            runtime_error(eval, line, "Out of memory creating class instance");
            return nova_val_none();
        }
        const NovaClass* init_owner = cls;
        const NovaStmt* init_decl = class_find_method_owner(cls, "init", 4, &init_owner);
        if (init_decl) {
            NovaValue init_fn = nova_val_func(init_decl, init_owner->closure ? init_owner->closure : eval->globals);
            NovaValue bound_init = make_bound_method_value(inst_val, init_fn);
            nova_free_value(&init_fn);
            NovaValue init_ret = call_value_kw_impl(eval, bound_init, argc, argv, steal_argv,
                                                   arg_names, arg_name_lens, line);
            nova_free_value(&init_ret);
            nova_free_value(&bound_init);
            if (eval->had_error) {
                nova_free_value(&inst_val);
                return nova_val_none();
            }
        } else if (argc > 0) {
            nova_free_value(&inst_val);
            runtime_error(eval, line, "Class has no 'init' method to accept arguments");
            return nova_val_none();
        }
        return inst_val;
    }

    /* Bound method call: obj.method(...) -> prepend 'self' */
    if (callee.kind == VAL_BOUND_METHOD) {
        NovaBoundMethod* bm = callee.as.bound_method_val;
        if (!bm) {
            runtime_error(eval, line, "Invalid bound method");
            return nova_val_none();
        }
        int total_argc = argc + 1;
        /* 여기는 저장해 둔 바운드 메서드를 부를 때만 온다 (obj.m(...) 는 바로 부르는 길로 감).
           재귀 한도를 줄이지 않으려고 스택 배열 대신 힙을 쓴다 */
        NovaValue* full_argv = (NovaValue*)calloc((size_t)total_argc, sizeof(NovaValue));
        const char** full_names = (const char**)calloc((size_t)total_argc, sizeof(const char*));
        int* full_lens = (int*)calloc((size_t)total_argc, sizeof(int));
        if (!full_argv || !full_names || !full_lens) {
            free(full_argv);
            free(full_names);
            free(full_lens);
            runtime_error(eval, line, "Out of memory calling bound method");
            return nova_val_none();
        }
        full_argv[0] = bm->receiver;
        full_names[0] = NULL;
        full_lens[0] = 0;
        for (int i = 0; i < argc; i++) {
            full_argv[i + 1] = argv ? argv[i] : nova_val_none();
            full_names[i + 1] = arg_names ? arg_names[i] : NULL;
            full_lens[i + 1] = arg_name_lens ? arg_name_lens[i] : 0;
        }
        /* receiver 는 빌린 값이라 가져가면 안 된다 → 여기서는 인자를 복사한다 */
        NovaValue out = call_value_kw_impl(eval, bm->method, total_argc, full_argv, NULL,
                                           full_names, full_lens, line);
        free(full_argv);
        free(full_names);
        free(full_lens);
        return out;
    }

    if (callee.kind == VAL_NATIVE_FUNC) {
        if (arg_names) {
            for (int i = 0; i < argc; i++) {
                if (arg_names[i] != NULL) {
                    runtime_error(eval, line, "Native functions do not support keyword arguments");
                    return nova_val_none();
                }
            }
        }
        if (!callee.as.native_fn) {
            runtime_error(eval, line, "Null native function pointer");
            return nova_val_none();
        }
        return callee.as.native_fn(eval, argc, argv, eval->user_data);
    }

    if (callee.kind != VAL_FUNC || !callee.as.func_val.decl) {
        runtime_error(eval, line, "Attempted to call a non-function value");
        return nova_val_none();
    }

    const NovaStmt* decl = callee.as.func_val.decl;
    int is_lambda = (decl->kind != STMT_FUNC_DEF);
    const NovaExpr* lambda_expr = is_lambda ? (const NovaExpr*)decl : NULL;

    int param_count = is_lambda ? lambda_expr->as.lambda_expr.param_count
                                : decl->as.func_def.param_count;
    const char* const* params = is_lambda ? lambda_expr->as.lambda_expr.params
                                          : decl->as.func_def.params;
    const int* param_lens = is_lambda ? lambda_expr->as.lambda_expr.param_lengths
                                      : decl->as.func_def.param_lengths;
    NovaExpr* const* defaults = is_lambda ? lambda_expr->as.lambda_expr.default_values
                                          : decl->as.func_def.default_values;
    const char* vararg_name = is_lambda ? lambda_expr->as.lambda_expr.vararg_name
                                        : decl->as.func_def.vararg_name;
    int vararg_len = is_lambda ? lambda_expr->as.lambda_expr.vararg_len
                               : decl->as.func_def.vararg_len;
    const char* kwarg_name = is_lambda ? lambda_expr->as.lambda_expr.kwarg_name
                                       : decl->as.func_def.kwarg_name;
    int kwarg_len = is_lambda ? lambda_expr->as.lambda_expr.kwarg_len
                              : decl->as.func_def.kwarg_len;

    if (param_count > 0 && (!params || !param_lens)) {
        runtime_error(eval, line, "Invalid function parameter metadata");
        return nova_val_none();
    }

    NovaList* varargs = vararg_name ? nova_list_new(4) : NULL;
    NovaDict* kwargs = kwarg_name ? nova_dict_new() : NULL;
    if ((vararg_name && !varargs) || (kwarg_name && !kwargs)) {
        nova_list_release(varargs);
        nova_dict_release(kwargs);
        runtime_error(eval, line, "Out of memory allocating variadic arguments");
        return nova_val_none();
    }

    /* 매개변수가 적으면 (거의 항상) 스택 배열을 쓴다 */
    NovaValue bound_buf[8];
    int bound_set_buf[8];
    NovaValue* bound_vals = NULL;
    int* bound_set = NULL;
    int bind_on_heap = param_count > 8;
    if (param_count > 0) {
        if (bind_on_heap) {
            bound_vals = (NovaValue*)calloc((size_t)param_count, sizeof(NovaValue));
            bound_set = (int*)calloc((size_t)param_count, sizeof(int));
        } else {
            bound_vals = bound_buf;
            bound_set = bound_set_buf;
        }
        if (!bound_vals || !bound_set) {
            free(bound_vals);
            free(bound_set);
            nova_list_release(varargs);
            nova_dict_release(kwargs);
            runtime_error(eval, line, "Out of memory binding function arguments");
            return nova_val_none();
        }
        for (int i = 0; i < param_count; i++) {
            bound_vals[i] = nova_val_none();
            bound_set[i] = 0;
        }
    }

    /* Bind supplied values before evaluating defaults. */
    int pos_idx = 0;
    int seen_keyword = 0;
    for (int i = 0; i < argc; i++) {
        const char* kname = arg_names ? arg_names[i] : NULL;
        if (!kname) {
            if (seen_keyword) {
                runtime_error(eval, line, "Positional argument cannot follow keyword argument");
                goto bind_fail;
            }
            if (pos_idx < param_count) {
                if (steal_argv) {
                    bound_vals[pos_idx] = steal_argv[i];
                    steal_argv[i] = nova_val_none();
                } else {
                    bound_vals[pos_idx] = argv ? nova_clone_value(argv[i]) : nova_val_none();
                }
                bound_set[pos_idx++] = 1;
            } else if (varargs) {
                if (!nova_list_append(varargs, argv ? argv[i] : nova_val_none())) {
                    runtime_error(eval, line, "Out of memory appending variadic args");
                    goto bind_fail;
                }
            } else {
                runtime_error(eval, line, "Too many positional arguments in function call");
                goto bind_fail;
            }
            continue;
        }

        seen_keyword = 1;
        int klen = arg_name_lens ? arg_name_lens[i] : 0;
        if (klen <= 0) {
            runtime_error(eval, line, "Invalid keyword argument name");
            goto bind_fail;
        }

        int slot = find_param_index(params, param_lens, param_count, kname, klen);
        if (slot >= 0) {
            if (slot >= param_count || !bound_set) {
                runtime_error(eval, line, "Invalid function parameter metadata");
                goto bind_fail;
            }
            if (bound_set[slot]) {
                runtime_errorf(eval, line, "Multiple values for argument '%.*s'", klen, kname);
                goto bind_fail;
            }
            if (steal_argv) {
                bound_vals[slot] = steal_argv[i];
                steal_argv[i] = nova_val_none();
            } else {
                bound_vals[slot] = argv ? nova_clone_value(argv[i]) : nova_val_none();
            }
            bound_set[slot] = 1;
            continue;
        }

        if (!kwargs) {
            runtime_errorf(eval, line, "Unexpected keyword argument '%.*s'", klen, kname);
            goto bind_fail;
        }
        NovaValue key = nova_val_string_n(kname, klen);
        if (key.kind != VAL_STRING) {
            nova_free_value(&key);
            runtime_error(eval, line, "Out of memory capturing keyword argument");
            goto bind_fail;
        }
        if (nova_dict_find(kwargs, key) >= 0) {
            nova_free_value(&key);
            runtime_errorf(eval, line, "Multiple values for keyword argument '%.*s'", klen, kname);
            goto bind_fail;
        }
        if (!nova_dict_set(kwargs, key, argv ? argv[i] : nova_val_none())) {
            nova_free_value(&key);
            runtime_error(eval, line, "Out of memory capturing keyword argument");
            goto bind_fail;
        }
        nova_free_value(&key);
    }

    NovaEnv* parent_env = callee.as.func_val.closure ? callee.as.func_val.closure : eval->globals;
    NovaEnv* call_env = call_env_acquire(eval, parent_env);
    if (!call_env) {
        runtime_error(eval, line, "Out of memory creating function call scope");
        goto bind_fail;
    }

    /* Fill defaults only after all positional and keyword values are bound. */
    for (int i = 0; i < param_count; i++) {
        if (!bound_set[i]) {
            if (defaults && defaults[i]) {
                NovaValue def_val = eval_expr(eval, call_env, defaults[i]);
                if (eval->had_error) {
                    nova_free_value(&def_val);
                    goto bind_fail_with_env;
                }
                bound_vals[i] = def_val;
                bound_set[i] = 1;
            } else {
                runtime_errorf(eval, line, "Missing required argument '%.*s'", param_lens[i], params[i]);
                goto bind_fail_with_env;
            }
        }
        /* 값은 복사하지 않고 env 로 옮긴다. 이름은 함수 선언 AST 에서 빌린다 */
        nova_env_push_owned(call_env, decl, params[i], param_lens[i], bound_vals[i]);
        bound_vals[i] = nova_val_none();
    }

    if (bind_on_heap) {
        free(bound_vals);
        free(bound_set);
    }

    if (varargs) {
        nova_env_push_owned(call_env, decl, vararg_name, vararg_len, nova_val_list_take(varargs));
    }
    if (kwargs) {
        nova_env_push_owned(call_env, decl, kwarg_name, kwarg_len, nova_val_dict_take(kwargs));
    }

    NovaValue ret_val = nova_val_none();
    if (is_lambda) {
        ret_val = eval_expr(eval, call_env, lambda_expr->as.lambda_expr.body_expr);
        if (eval->had_error) {
            nova_free_value(&ret_val);
            ret_val = nova_val_none();
        }
    } else {
        NovaExecResult body_res = vm_exec_function_body(eval, call_env, decl);
        if (body_res.flow == FLOW_RETURN) {
            ret_val = body_res.value;
        } else {
            nova_free_value(&body_res.value);
            if (body_res.flow == FLOW_BREAK || body_res.flow == FLOW_CONTINUE) {
                runtime_error(eval, line, "Loop control statement used outside of a loop");
            }
        }
    }

    call_env_finish(eval, call_env);
    return ret_val;

bind_fail_with_env:
    call_env_finish(eval, call_env);
bind_fail:
    for (int j = 0; j < param_count; j++) nova_free_value(&bound_vals[j]);
    if (bind_on_heap) {
        free(bound_vals);
        free(bound_set);
    }
    nova_list_release(varargs);
    nova_dict_release(kwargs);
    return nova_val_none();
}

NovaValue nova_call_value(NovaEvaluator* eval, NovaValue callee, int argc, const NovaValue* argv, int line) {
    return nova_call_value_kw(eval, callee, argc, argv, NULL, NULL, line);
}

/* 다시 계산해도 부작용이 없는 자리(변수 · a[i] · a.b 조합)인지: 메서드 문법이 원래 자리를 고칠 수 있게 */
static int is_pure_lvalue(const NovaExpr* e) {
    if (!e) return 0;
    if (e->kind == EXPR_VAR) return 1;
    if (e->kind == EXPR_GET_PROP) return is_pure_lvalue(e->as.prop.target);
    if (e->kind == EXPR_INDEX) {
        const NovaExpr* i = e->as.index.index;
        int simple = i && (i->kind == EXPR_VAR || i->kind == EXPR_LITERAL_NUMBER ||
                           i->kind == EXPR_LITERAL_STRING || i->kind == EXPR_LITERAL_BOOL);
        return simple && is_pure_lvalue(e->as.index.target);
    }
    return 0;
}

/* 리스트 · 문자열 · dict · 숫자의 메서드 → 같은 이름의 내장 함수 (첫 인자로 넘김). Python 이름 별칭도 */
static const char* builtin_method_name(NovaValueKind k, const char* name, int len) {
    static const char* list_m[] = {"push", "pop", "insert", "remove", "clear", "contains", "index", "find", "count",
                                   "sort", "sorted", "reverse", "slice", "sum", "min", "max", "unique", "join", "len",
                                   "get", "map", "filter", "any", "all", "enumerate", "shuffled", "choice", "copy", "reversed",
                                   "__extend", NULL};
    static const char* str_m[] = {"upper", "lower", "split", "trim", "replace", "find", "index", "count", "starts_with",
                                  "ends_with", "repeat", "reverse", "slice", "len", "contains", "join",
                                  "pad_left", "pad_right", "reversed", "enumerate", "sorted", NULL};
    static const char* dict_m[] = {"keys", "values", "items", "get", "pop", "remove", "clear", "contains", "merge", "len", "copy",
                                   "__update", NULL};
    static const char* num_m[] = {"abs", "floor", "ceil", "round", "sqrt", "clamp", "sign", NULL};
    static const struct { const char* from; const char* to; } alias[] = {
        {"append", "push"}, {"strip", "trim"}, {"startswith", "starts_with"}, {"endswith", "ends_with"},
        {"has", "contains"}, {"extend", "__extend"}, {"update", "__update"}, {NULL, NULL}};
    for (int i = 0; alias[i].from; i++) {
        if ((int)strlen(alias[i].from) == len && strncmp(alias[i].from, name, (size_t)len) == 0) {
            name = alias[i].to;
            len = (int)strlen(name);
            break;
        }
    }
    const char** set = k == VAL_LIST ? list_m : k == VAL_STRING ? str_m : k == VAL_DICT ? dict_m : k == VAL_NUMBER ? num_m : NULL;
    for (int i = 0; set && set[i]; i++) {
        if ((int)strlen(set[i]) == len && strncmp(set[i], name, (size_t)len) == 0) return set[i];
    }
    return NULL;
}

/* obj.m(args): obj 가 리스트 · 문자열 · dict · 숫자면 m(obj, args) 로 부른다 (push · sort 같은 건 원래 자리를 고친다).
   객체(instance)면 0 을 돌려서 원래 메서드 호출로 */
/* obj.method(args) 빠른 길: 대상이 인스턴스이고 같은 이름의 속성이 없고 클래스에 메서드가 있을 때만.
   바운드 메서드 값(힙 할당)을 만드는 대신 self 를 첫 인자로 붙여 함수를 바로 부른다.
   계산 순서(대상 → 메서드 찾기 → 인자 → 호출)와 오류는 원래 길과 같다.
   tv 는 이미 계산한 대상 값이고 소유권을 넘겨받는다.
   그 밖의 경우는 tv 를 놓고 *handled = 0 으로 돌아가며 원래 길이 처리한다 */
/* noinline: 버퍼가 try_builtin_method 프레임에 붙어 모든 호출의 스택을 키우지 않게 */
static NOVA_NOINLINE NovaValue call_instance_method_direct(NovaEvaluator* eval, NovaEnv* env,
                                             const NovaExpr* expr, NovaValue tv, int* handled) {
    const NovaExpr* callee = expr->as.call.callee;
    const char* mname = callee->as.prop.name_start;
    int mlen = callee->as.prop.name_length;
    *handled = 0;
    if (tv.kind != VAL_INSTANCE || !tv.as.instance_val ||
        instance_find_prop(tv.as.instance_val, mname, mlen) >= 0) {
        nova_free_value(&tv);
        return nova_val_none();
    }
    NovaInstance* inst = tv.as.instance_val;
    const NovaClass* owner = inst->klass;
    const NovaStmt* method_decl = class_find_method_owner(inst->klass, mname, mlen, &owner);
    if (!method_decl) {
        nova_free_value(&tv);
        return nova_val_none();
    }
    *handled = 1;
    /* 메서드 함수 값은 참조를 따로 잡지 않고 빌린다 (선언 · 클로저의 참조 카운트를 올렸다 내리는 비용을 아낀다).
       대신 호출이 끝날 때까지 객체를 하나 더 붙잡아 둔다: 객체 → 클래스 → 클래스 선언(메서드 선언 포함) · 클로저가
       모두 살아 있으므로 빌린 값이 가리키는 것도 사라지지 않는다 (메서드 안에서 self 를 바꿔도 마찬가지) */
    NovaValue keep_self = nova_clone_value(tv);
    NovaValue fn_val;
    memset(&fn_val, 0, sizeof fn_val);
    fn_val.kind = VAL_FUNC;
    fn_val.as.func_val.decl = method_decl;
    fn_val.as.func_val.closure = owner && owner->closure ? owner->closure : eval->globals;

    int argc = expr->as.call.arg_count;
    int total = argc + 1;
    NovaValue argv_buf[8];
    const char* names_buf[8];
    int lens_buf[8];
    int on_heap = total > 8;
    NovaValue* full_argv = on_heap ? (NovaValue*)calloc((size_t)total, sizeof(NovaValue)) : argv_buf;
    const char** full_names = on_heap ? (const char**)calloc((size_t)total, sizeof(const char*)) : names_buf;
    int* full_lens = on_heap ? (int*)calloc((size_t)total, sizeof(int)) : lens_buf;
    NovaValue result = nova_val_none();
    if (!full_argv || !full_names || !full_lens) {
        runtime_error(eval, expr->line, "Out of memory evaluating arguments");
        nova_free_value(&tv);
        goto done;
    }
    full_argv[0] = tv; /* self (소유권을 넘긴다) */
    full_names[0] = NULL;
    full_lens[0] = 0;
    int got = 1;
    for (int i = 0; i < argc; i++) {
        full_argv[i + 1] = eval_expr(eval, env, expr->as.call.args[i]);
        got++;
        full_names[i + 1] = expr->as.call.arg_names ? expr->as.call.arg_names[i] : NULL;
        full_lens[i + 1] = expr->as.call.arg_name_lengths ? expr->as.call.arg_name_lengths[i] : 0;
        if (eval->had_error) break;
    }
    if (!eval->had_error) {
        result = call_value_checked(eval, fn_val, total, full_argv, full_argv,
                                    full_names, full_lens, expr->line);
    }
    for (int i = 0; i < got; i++) nova_free_value(&full_argv[i]);
done:
    if (on_heap) {
        free(full_argv);
        free((void*)full_names);
        free(full_lens);
    }
    nova_free_value(&keep_self); /* fn_val 은 빌린 값이라 놓지 않는다 */
    return result;
}

static NOVA_NOINLINE int try_builtin_method(NovaEvaluator* eval, NovaEnv* env, const NovaExpr* expr, NovaValue* out) {
    const NovaExpr* callee = expr->as.call.callee;
    const NovaExpr* target = callee->as.prop.target;
    if (target && target->kind == EXPR_SUPER) return 0; /* super().m(...) 는 원래 길로 */
    int pure = is_pure_lvalue(target);
    NovaValue tv = eval_expr(eval, env, target);
    if (eval->had_error) {
        nova_free_value(&tv);
        *out = nova_val_none();
        return 1;
    }
    int is_obj = (tv.kind == VAL_INSTANCE || tv.kind == VAL_CLASS);
    if (is_obj && pure) {
        if (tv.kind == VAL_INSTANCE) {
            /* 인스턴스 메서드는 바운드 메서드 값을 만들지 않고 바로 부른다 */
            int handled = 0;
            NovaValue r = call_instance_method_direct(eval, env, expr, tv, &handled);
            if (handled) {
                *out = r;
                return 1;
            }
            return 0;
        }
        nova_free_value(&tv);
        return 0;
    }
    /* 다시 계산하면 안 되는 대상(함수 호출 결과 등)은 임시 변수에 담는다 */
    NovaEnv* use_env = env;
    NovaExpr tmp_var;
    memset(&tmp_var, 0, sizeof tmp_var);
    tmp_var.kind = EXPR_VAR;
    tmp_var.line = expr->line;
    tmp_var.ref_count = 1;
    tmp_var.as.ident.start = "__method_target";
    tmp_var.as.ident.length = 15;
    const NovaExpr* target_e = target;
    if (!pure) {
        use_env = nova_env_new(env);
        if (!use_env) {
            nova_free_value(&tv);
            runtime_error(eval, expr->line, "Out of memory");
            *out = nova_val_none();
            return 1;
        }
        env_set_local(use_env, "__method_target", 15, tv);
        target_e = &tmp_var;
    }
    NovaValueKind kind = tv.kind;
    nova_free_value(&tv);

    if (is_obj) {
        /* 객체 메서드: 대상만 임시 변수로 바꿔서 원래 호출 */
        NovaExpr prop = *callee;
        prop.as.prop.target = (NovaExpr*)target_e;
        NovaExpr call = *expr;
        call.as.call.callee = &prop;
        *out = eval_call(eval, use_env, &call);
        nova_env_release(use_env);
        return 1;
    }

    /* 같은 자리의 메서드는 거의 늘 같은 종류의 값에 부른다: 이름 찾기를 한 번만 */
    int* hint = &((NovaExpr*)callee)->as.prop.method_hint;
    int known = NOVA_HINT_LOAD(hint);
    int chain_id = known > 0 && known / 64 == (int)kind ? known % 64 : 0;
    const char* bname = chain_id ? k_call_chain_builtins[chain_id - 1]
                                 : builtin_method_name(kind, callee->as.prop.name_start, callee->as.prop.name_length);
    if (!bname) {
        char msg[160];
        snprintf(msg, sizeof msg, "%s has no method '%.*s'", type_name_of_value((NovaValue){.kind = kind}),
                 callee->as.prop.name_length, callee->as.prop.name_start);
        runtime_error(eval, expr->line, msg);
        if (use_env != env) nova_env_release(use_env);
        *out = nova_val_none();
        return 1;
    }
    if (!chain_id) {
        chain_id = is_call_chain_builtin(bname, (int)strlen(bname));
        if (chain_id) NOVA_HINT_STORE(hint, (int)kind * 64 + chain_id);
    }
    int n = expr->as.call.arg_count + 1;
    /* 인자가 적으면 (거의 항상) 스택 배열 */
    NovaExpr* args_buf[4] = {0};
    const char* names_buf[4] = {0};
    int lens_buf[4] = {0};
    int on_heap = n > 4;
    NovaExpr** args = on_heap ? (NovaExpr**)calloc((size_t)n, sizeof(NovaExpr*)) : args_buf;
    const char** names = on_heap ? (const char**)calloc((size_t)n, sizeof(char*)) : names_buf;
    int* name_lens = on_heap ? (int*)calloc((size_t)n, sizeof(int)) : lens_buf;
    if (!args || !names || !name_lens) {
        free(args);
        free((void*)names);
        free(name_lens);
        if (use_env != env) nova_env_release(use_env);
        runtime_error(eval, expr->line, "Out of memory");
        *out = nova_val_none();
        return 1;
    }
    /* 대상이 두 번째 인자인 함수: "-".join(xs) → join(xs, "-"), xs.map(f) → map(f, xs) */
    int is_join_str = (kind == VAL_STRING && strcmp(bname, "join") == 0) ||
                      strcmp(bname, "map") == 0 || strcmp(bname, "filter") == 0;
    for (int i = 0; i < expr->as.call.arg_count; i++) {
        args[i + 1] = expr->as.call.args[i];
        names[i + 1] = expr->as.call.arg_names ? expr->as.call.arg_names[i] : NULL;
        name_lens[i + 1] = expr->as.call.arg_name_lengths ? expr->as.call.arg_name_lengths[i] : 0;
    }
    args[0] = (NovaExpr*)target_e;
    if (is_join_str && n == 2) {
        args[0] = args[1];
        args[1] = (NovaExpr*)target_e;
    }
    NovaExpr fn;
    memset(&fn, 0, sizeof fn);
    fn.kind = EXPR_VAR;
    fn.line = expr->line;
    fn.ref_count = 1;
    fn.as.ident.start = bname;
    fn.as.ident.length = (int)strlen(bname);
    fn.as.ident.builtin_hint = chain_id ? chain_id + NOVA_BUILTIN_HINT_BASE : 2;
    NovaExpr call = *expr;
    call.as.call.callee = &fn;
    call.as.call.args = args;
    call.as.call.arg_names = names;
    call.as.call.arg_name_lengths = name_lens;
    call.as.call.arg_expansions = NULL;
    call.as.call.arg_count = n;
    *out = eval_call(eval, use_env, &call);
    if (on_heap) {
        free(args);
        free((void*)names);
        free(name_lens);
    }
    if (use_env != env) nova_env_release(use_env);
    return 1;
}

typedef struct {
    NovaValue value;
    const char* name;
    int name_len;
    char* owned_name;
} NovaEvaluatedArg;

static int append_evaluated_arg(NovaEvaluatedArg** items, int* count, int* capacity,
                                NovaValue value, const char* name, int name_len,
                                int copy_name) {
    if (*count == INT_MAX) return 0;
    if (*count >= *capacity) {
        int next_capacity = *capacity > 0 ? *capacity * 2 : 8;
        if (next_capacity < *capacity || next_capacity <= *count) return 0;
        NovaEvaluatedArg* next = (NovaEvaluatedArg*)realloc(
            *items, sizeof(NovaEvaluatedArg) * (size_t)next_capacity);
        if (!next) return 0;
        *items = next;
        *capacity = next_capacity;
    }

    char* owned_name = copy_name ? nova_dup_n(name, name_len) : NULL;
    if (copy_name && !owned_name) return 0;
    NovaEvaluatedArg* item = &(*items)[(*count)++];
    item->value = value;
    item->name = copy_name ? owned_name : name;
    item->name_len = name_len;
    item->owned_name = owned_name;
    return 1;
}

static void free_evaluated_args(NovaEvaluatedArg* items, int count) {
    for (int i = 0; i < count; i++) {
        nova_free_value(&items[i].value);
        free(items[i].owned_name);
    }
    free(items);
}

static NovaValue eval_call_with_expansions(NovaEvaluator* eval, NovaEnv* env,
                                           const NovaExpr* expr) {
    NovaEvaluatedArg* positional = NULL;
    NovaEvaluatedArg* keywords = NULL;
    int positional_count = 0, positional_capacity = 0;
    int keyword_count = 0, keyword_capacity = 0;
    NovaValue result = nova_val_none();

    for (int i = 0; i < expr->as.call.arg_count && !eval->had_error; i++) {
        NovaArgExpansion expansion = expr->as.call.arg_expansions
            ? (NovaArgExpansion)expr->as.call.arg_expansions[i]
            : NOVA_ARG_NORMAL;
        NovaValue value = eval_expr(eval, env, expr->as.call.args[i]);
        if (eval->had_error) {
            nova_free_value(&value);
            break;
        }

        if (expansion == NOVA_ARG_NORMAL) {
            const char* name = expr->as.call.arg_names ? expr->as.call.arg_names[i] : NULL;
            int name_len = expr->as.call.arg_name_lengths
                ? expr->as.call.arg_name_lengths[i] : 0;
            NovaEvaluatedArg** dst = name ? &keywords : &positional;
            int* count = name ? &keyword_count : &positional_count;
            int* capacity = name ? &keyword_capacity : &positional_capacity;
            if (!append_evaluated_arg(dst, count, capacity, value, name, name_len, 0)) {
                nova_free_value(&value);
                runtime_error(eval, expr->line, "Out of memory expanding call arguments");
            }
        } else if (expansion == NOVA_ARG_SPREAD_POSITIONAL) {
            int ok = 1;
            if (value.kind == VAL_LIST && value.as.list_val) {
                for (int j = 0; j < value.as.list_val->count; j++) {
                    NovaValue item = nova_clone_value(value.as.list_val->items[j]);
                    if (!append_evaluated_arg(&positional, &positional_count,
                                              &positional_capacity, item, NULL, 0, 0)) {
                        nova_free_value(&item);
                        ok = 0;
                        break;
                    }
                }
            } else if (value.kind == VAL_DICT && value.as.dict_val) {
                for (int j = 0; j < value.as.dict_val->count; j++) {
                    NovaValue item = nova_clone_value(value.as.dict_val->keys[j]);
                    if (!append_evaluated_arg(&positional, &positional_count,
                                              &positional_capacity, item, NULL, 0, 0)) {
                        nova_free_value(&item);
                        ok = 0;
                        break;
                    }
                }
            } else if (value.kind == VAL_STRING) {
                const char* chars = value.as.string_val.chars ? value.as.string_val.chars : "";
                int length = value.as.string_val.length;
                for (int byte = 0; byte < length;) {
                    int char_len = nova_utf8_char_len(chars, length, byte);
                    NovaValue item = nova_val_string_n(chars + byte, char_len);
                    if (item.kind != VAL_STRING ||
                        !append_evaluated_arg(&positional, &positional_count,
                                              &positional_capacity, item, NULL, 0, 0)) {
                        nova_free_value(&item);
                        ok = 0;
                        break;
                    }
                    byte += char_len;
                }
            } else {
                runtime_error(eval, expr->line, "Positional argument unpacking requires a list, dict or string");
                ok = 0;
            }
            nova_free_value(&value);
            if (!ok && !eval->had_error) {
                runtime_error(eval, expr->line, "Out of memory expanding positional arguments");
            }
        } else if (expansion == NOVA_ARG_SPREAD_KEYWORD) {
            if (value.kind != VAL_DICT || !value.as.dict_val) {
                runtime_error(eval, expr->line, "Keyword argument unpacking requires a dict");
            } else {
                NovaDict* dict = value.as.dict_val;
                for (int j = 0; j < dict->count; j++) {
                    NovaValue key = dict->keys[j];
                    if (key.kind != VAL_STRING || !key.as.string_val.chars) {
                        runtime_error(eval, expr->line, "Keyword argument names must be strings");
                        break;
                    }
                    NovaValue item = nova_clone_value(dict->values[j]);
                    if (!append_evaluated_arg(&keywords, &keyword_count, &keyword_capacity,
                                              item, key.as.string_val.chars,
                                              key.as.string_val.length, 1)) {
                        nova_free_value(&item);
                        runtime_error(eval, expr->line, "Out of memory expanding keyword arguments");
                        break;
                    }
                }
            }
            nova_free_value(&value);
        } else {
            nova_free_value(&value);
            runtime_error(eval, expr->line, "Invalid call argument expansion");
        }
    }

    if (!eval->had_error) {
        if (keyword_count > INT_MAX - positional_count) {
            runtime_error(eval, expr->line, "Too many expanded call arguments");
        } else {
            int total = positional_count + keyword_count;
            NovaEvaluatedArg* expanded = total > 0
                ? (NovaEvaluatedArg*)calloc((size_t)total, sizeof(NovaEvaluatedArg))
                : NULL;
            NovaExpr* nodes = total > 0
                ? (NovaExpr*)calloc((size_t)total, sizeof(NovaExpr))
                : NULL;
            NovaExpr** args = total > 0
                ? (NovaExpr**)calloc((size_t)total, sizeof(NovaExpr*))
                : NULL;
            const char** names = total > 0
                ? (const char**)calloc((size_t)total, sizeof(const char*))
                : NULL;
            int* name_lens = total > 0 ? (int*)calloc((size_t)total, sizeof(int)) : NULL;
            if (total > 0 && (!expanded || !nodes || !args || !names || !name_lens)) {
                free(expanded);
                free(nodes);
                free(args);
                free((void*)names);
                free(name_lens);
                runtime_error(eval, expr->line, "Out of memory preparing expanded call");
            } else {
                for (int i = 0; i < positional_count; i++) expanded[i] = positional[i];
                for (int i = 0; i < keyword_count; i++) expanded[positional_count + i] = keywords[i];
                free(positional);
                free(keywords);
                positional = NULL;
                keywords = NULL;
                positional_count = keyword_count = 0;

                for (int i = 0; i < total; i++) {
                    nodes[i].kind = EXPR_RUNTIME_VALUE;
                    nodes[i].line = expr->line;
                    nodes[i].ref_count = 1;
                    nodes[i].as.runtime_value = &expanded[i].value;
                    args[i] = &nodes[i];
                    names[i] = expanded[i].name;
                    name_lens[i] = expanded[i].name_len;
                }
                NovaExpr call = *expr;
                call.as.call.args = args;
                call.as.call.arg_names = names;
                call.as.call.arg_name_lengths = name_lens;
                call.as.call.arg_expansions = NULL;
                call.as.call.arg_count = total;
                call.as.call.arg_capacity = total;
                result = eval_call(eval, env, &call);
                free_evaluated_args(expanded, total);
                free(nodes);
                free(args);
                free((void*)names);
                free(name_lens);
            }
        }
    }

    free_evaluated_args(positional, positional_count);
    free_evaluated_args(keywords, keyword_count);
    return result;
}

/* 내장 함수 이름 비교 사슬. 따로 떼어 두면 사용자 함수 호출마다 eval_call 의 큰 스택 프레임을 쓰지 않아서
   깊은 재귀에 쓸 스택이 늘어난다. 처리하면 *handled = 1 */
/* 아래 이름 비교는 길이를 먼저 확인하므로 strncmp 대신 memcmp (상수 길이라 컴파일러가 함수 호출 없이 비교한다) */
/* 리스트로 보기: 리스트는 그대로, 문자열은 글자들, dict 는 키들. 새 참조를 돌려준다 (다른 종류 · 실패는 NULL) */
NovaList* nova_value_as_list(NovaValue v) {
    if (v.kind == VAL_LIST && v.as.list_val) {
        nova_list_retain(v.as.list_val);
        return v.as.list_val;
    }
    if (v.kind == VAL_STRING) return string_split_list(v.as.string_val.chars, v.as.string_val.length, "", 0, -1);
    if (v.kind == VAL_DICT && v.as.dict_val) {
        NovaList* ks = nova_list_new(v.as.dict_val->count > 0 ? v.as.dict_val->count : 1);
        for (int i = 0; ks && i < v.as.dict_val->count; i++) nova_list_append(ks, v.as.dict_val->keys[i]);
        return ks;
    }
    return NULL;
}

/* split(글) · split(글, 구분, 최대 횟수) */
static NOVA_NOINLINE NovaValue eval_split_more(NovaEvaluator* eval, NovaEnv* env, const NovaExpr* expr) {
    NovaValue v[3] = {nova_val_none(), nova_val_none(), nova_val_none()};
    int n = expr->as.call.arg_count;
    for (int i = 0; i < n && !eval->had_error; i++) v[i] = eval_expr(eval, env, expr->as.call.args[i]);
    NovaValue res = nova_val_none();
    if (!eval->had_error) {
        if (v[0].kind != VAL_STRING || (n == 3 && (v[1].kind != VAL_STRING || v[2].kind != VAL_NUMBER))) {
            runtime_error(eval, expr->line, n == 1 ? "split() requires a string"
                                                   : "split(text, separator, limit) takes two strings and a number");
        } else {
            double lim = n == 3 ? v[2].as.number_val : -1;
            NovaList* parts = n == 1
                ? string_split_spaces(v[0].as.string_val.chars, v[0].as.string_val.length)
                : string_split_list(v[0].as.string_val.chars, v[0].as.string_val.length, v[1].as.string_val.chars,
                                    v[1].as.string_val.length, lim >= 0 && lim < INT_MAX ? (int)lim : -1);
            if (parts) res = nova_val_list_take(parts);
            else runtime_error(eval, expr->line, "Out of memory splitting string");
        }
    }
    for (int i = 0; i < n; i++) nova_free_value(&v[i]);
    return res;
}

/* xs.extend(다른 목록) · d.update(다른 dict): 원래 자리를 고친다 (CoW) */
static NOVA_NOINLINE NovaValue eval_extend_update(NovaEvaluator* eval, NovaEnv* env, const NovaExpr* expr, int update) {
    if (expr->as.call.arg_count != 2) {
        runtime_error(eval, expr->line, update ? "update() takes one dict" : "extend() takes one list");
        return nova_val_none();
    }
    NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
    NovaValue more = eval->had_error ? nova_val_none() : eval_expr(eval, env, expr->as.call.args[1]);
    if (!eval->had_error) {
        NovaList* add = update ? NULL : nova_value_as_list(more);
        if (update ? (more.kind != VAL_DICT || !more.as.dict_val) : !add) {
            runtime_error(eval, expr->line, update ? "update() requires a dict" : "extend() requires a list, string or dict");
        } else if (cow_prepare_target(eval, env, expr->as.call.args[0], &target, expr->line)) {
            int ok = 1;
            if (update) {
                const NovaDict* m = more.as.dict_val;
                for (int i = 0; ok && i < m->count; i++) ok = nova_dict_set(target.as.dict_val, m->keys[i], m->values[i]);
            } else {
                int n = add->count;
                for (int i = 0; ok && i < n; i++) ok = nova_list_append(target.as.list_val, add->items[i]);
            }
            if (!ok) runtime_error(eval, expr->line, "Out of memory");
        }
        if (add) nova_list_release(add);
    }
    nova_free_value(&more);
    nova_free_value(&target);
    return nova_val_none();
}

/* 전부 숫자 (NaN 없음) 면 가장 작은 · 큰 것의 자리 (같으면 먼저 나온 것), 아니면 -1 */
static int number_extreme(const NovaValue* items, int n, int want_max) {
    int best = 0;
    for (int i = 0; i < n; i++) {
        if (items[i].kind != VAL_NUMBER || isnan(items[i].as.number_val)) return -1;
        if (want_max ? items[i].as.number_val > items[best].as.number_val
                     : items[i].as.number_val < items[best].as.number_val) best = i;
    }
    return n > 0 ? best : -1;
}

static NOVA_NOINLINE NovaValue eval_call_builtin(NovaEvaluator* eval, NovaEnv* env, const NovaExpr* expr, int* handled) {
    *handled = 1;
    if (expr->as.call.callee->kind == EXPR_VAR && expr->as.call.callee->as.ident.length == 8 &&
        expr->as.call.callee->as.ident.start[0] == '_') {
        /* 메서드로만 부를 수 있는 것 (update 같은 이름은 스크립트가 함수 이름으로 많이 써서 전역에 안 둔다) */
        if (memcmp(expr->as.call.callee->as.ident.start, "__extend", 8) == 0) return eval_extend_update(eval, env, expr, 0);
        if (memcmp(expr->as.call.callee->as.ident.start, "__update", 8) == 0) return eval_extend_update(eval, env, expr, 1);
    }

    /* 이름을 차례로 비교하지 않고 바로 그 자리로 간다 (번호는 k_call_chain_builtins 의 순서 + 1) */
    if (expr->as.call.callee->kind == EXPR_VAR) {
        switch (NOVA_HINT_LOAD(&expr->as.call.callee->as.ident.builtin_hint) - NOVA_BUILTIN_HINT_BASE) {
            case 1: goto b_print; /* print */
            case 2: goto b_type; /* type */
            case 3: goto b_str; /* str */
            case 4: goto b_num; /* num */
            case 5: goto b_reverse; /* reverse */
            case 6: goto b_unique; /* unique */
            case 7: goto b_ordering; /* sorted */
            case 8: goto b_ordering; /* sort */
            case 9: goto b_ordering; /* min */
            case 10: goto b_ordering; /* max */
            case 11: goto b_math; /* abs */
            case 12: goto b_math; /* floor */
            case 13: goto b_math; /* round */
            case 14: goto b_math; /* ceil */
            case 15: goto b_count; /* count */
            case 16: goto b_find; /* find */
            case 17: goto b_repeat; /* repeat */
            case 18: goto b_sum; /* sum */
            case 19: goto b_len; /* len */
            case 20: goto b_push; /* push */
            case 21: goto b_pop; /* pop */
            case 22: goto b_clear; /* clear */
            case 23: goto b_contains; /* contains */
            case 24: goto b_insert; /* insert */
            case 25: goto b_index; /* index */
            case 26: goto b_remove; /* remove */
            case 27: goto b_slice; /* slice */
            case 28: goto b_case; /* upper */
            case 29: goto b_case; /* lower */
            case 30: goto b_trim; /* trim */
            case 31: goto b_trim; /* strip */
            case 32: goto b_pad; /* pad_left */
            case 33: goto b_pad; /* pad_right */
            case 34: goto b_split; /* split */
            case 35: goto b_replace; /* replace */
            case 36: goto b_join; /* join */
            case 37: goto b_starts_with; /* starts_with */
            case 38: goto b_ends_with; /* ends_with */
            case 39: goto b_range; /* range */
            case 40: goto b_xor; /* xor */
            default: break;
        }
    }
b_print:
    /* Built-in: print(...) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 5 &&
        memcmp(expr->as.call.callee->as.ident.start, "print", 5) == 0) {
        /* 인자를 전부 계산한 뒤에 출력 (중간에 오류가 나면 아무것도 안 찍는다, Python 과 같음) */
        int n = expr->as.call.arg_count;
        NovaValue* vals = n > 0 ? (NovaValue*)calloc((size_t)n, sizeof(NovaValue)) : NULL;
        if (n > 0 && !vals) {
            runtime_error(eval, expr->line, "Out of memory in print()");
            return nova_val_none();
        }
        int got = 0;
        const NovaValue* sep = NULL;
        const NovaValue* end = NULL;
        for (; got < n; got++) {
            vals[got] = eval_expr(eval, env, expr->as.call.args[got]);
            const char* an = expr->as.call.arg_names ? expr->as.call.arg_names[got] : NULL;
            if (!eval->had_error && an) {
                int al = expr->as.call.arg_name_lengths ? expr->as.call.arg_name_lengths[got] : (int)strlen(an);
                int is_sep = al == 3 && strncmp(an, "sep", 3) == 0, is_end = al == 3 && strncmp(an, "end", 3) == 0;
                if (!is_sep && !is_end) {
                    runtime_errorf(eval, expr->line, "print() got an unexpected keyword argument '%.*s'", al, an);
                } else if (vals[got].kind != VAL_STRING) {
                    runtime_error(eval, expr->line, "print() sep and end must be strings");
                } else if (is_sep) {
                    sep = &vals[got];
                } else {
                    end = &vals[got];
                }
            }
            if (eval->had_error) {
                got++;
                break;
            }
        }
        if (!eval->had_error) {
            int shown = 0;
            for (int i = 0; i < n; i++) {
                if (expr->as.call.arg_names && expr->as.call.arg_names[i]) continue;
                if (shown++ > 0) {
                    if (sep) nova_print_value(*sep);
                    else putchar(' ');
                }
                nova_print_value(vals[i]);
            }
            if (end) nova_print_value(*end);
            else putchar('\n');
        }
        for (int i = 0; i < got; i++) nova_free_value(&vals[i]);
        free(vals);
        return nova_val_none();
    }

b_type:
    /* Built-in: type(val) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 4 &&
        memcmp(expr->as.call.callee->as.ident.start, "type", 4) == 0) {
        if (expr->as.call.arg_count != 1) {
            runtime_error(eval, expr->line, "type() takes 1 argument");
            return nova_val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return nova_val_none();
        }
        const char* tname = type_name_of_value(target);
        NovaValue res = nova_val_string_n(tname, (int)strlen(tname));
        nova_free_value(&target);
        return res;
    }

b_str:
    /* Built-in: str(val) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 3 &&
        memcmp(expr->as.call.callee->as.ident.start, "str", 3) == 0) {
        if (expr->as.call.arg_count != 1) {
            runtime_error(eval, expr->line, "str() takes 1 argument");
            return nova_val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return nova_val_none();
        }
        int slen = 0;
        char* s = value_to_cstr_alloc(target, &slen);
        NovaValue res = nova_val_none();
        if (!s) {
            runtime_error(eval, expr->line, "str() failed to convert value");
        } else {
            res = nova_val_string_n(s, slen);
            free(s);
        }
        nova_free_value(&target);
        return res;
    }

b_num:
    /* Built-in: num(val) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 3 &&
        memcmp(expr->as.call.callee->as.ident.start, "num", 3) == 0) {
        if (expr->as.call.arg_count != 1) {
            runtime_error(eval, expr->line, "num() takes 1 argument");
            return nova_val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return nova_val_none();
        }
        NovaValue res = nova_val_none();
        if (target.kind == VAL_NUMBER) {
            res = nova_val_number(target.as.number_val);
        } else if (target.kind == VAL_BOOL) {
            res = nova_val_number(target.as.bool_val ? 1.0 : 0.0);
        } else if (target.kind == VAL_STRING) {
            char* s = nova_dup_n(target.as.string_val.chars, target.as.string_val.length);
            if (!s) {
                runtime_error(eval, expr->line, "Out of memory in num()");
            } else {
                const char* p = s;
                while (*p && isspace((unsigned char)*p)) p++;
                if (*p == '\0') {
                    runtime_error(eval, expr->line, "num() cannot convert empty string");
                } else {
                    errno = 0;
                    char* endp = NULL;
                    double parsed = strtod(p, &endp);
                    while (endp && *endp && isspace((unsigned char)*endp)) endp++;
                    if (errno != 0 || endp == p || (endp && *endp != '\0') || !isfinite(parsed)) {
                        runtime_error(eval, expr->line, "num() invalid numeric string");
                    } else {
                        res = nova_val_number(parsed);
                    }
                }
                free(s);
            }
        } else {
            runtime_error(eval, expr->line, "num() requires a number, bool, or numeric string");
        }
        nova_free_value(&target);
        return res;
    }

b_reverse:
    /* Built-in: reverse(list_or_str) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 7 &&
        memcmp(expr->as.call.callee->as.ident.start, "reverse", 7) == 0) {
        if (expr->as.call.arg_count != 1) {
            runtime_error(eval, expr->line, "reverse() takes 1 argument");
            return nova_val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return nova_val_none();
        }
        NovaValue res = nova_val_none();
        if (target.kind == VAL_LIST && target.as.list_val && target.as.list_val->ref_count > 0) {
            NovaList* rev = list_reverse_new(target.as.list_val);
            if (!rev) {
                runtime_error(eval, expr->line, "Out of memory reversing list");
            } else {
                res = nova_val_list_take(rev);
            }
        } else if (target.kind == VAL_STRING) {
            res = string_reverse_val(target.as.string_val.chars, target.as.string_val.length);
            if (res.kind != VAL_STRING) {
                runtime_error(eval, expr->line, "Out of memory reversing string");
            }
        } else {
            runtime_error(eval, expr->line, "reverse() requires a list or string");
        }
        nova_free_value(&target);
        return res;
    }

b_unique:
    /* Built-in: unique(list) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 6 &&
        memcmp(expr->as.call.callee->as.ident.start, "unique", 6) == 0) {
        if (expr->as.call.arg_count != 1) {
            runtime_error(eval, expr->line, "unique() takes 1 argument");
            return nova_val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return nova_val_none();
        }
        NovaValue res = nova_val_none();
        if (target.kind != VAL_LIST || !target.as.list_val || target.as.list_val->ref_count <= 0) {
            runtime_error(eval, expr->line, "unique() requires a list");
        } else {
            NovaList* uniq = list_unique_new(target.as.list_val);
            if (!uniq) {
                runtime_error(eval, expr->line, "Out of memory creating unique list");
            } else {
                res = nova_val_list_take(uniq);
            }
        }
        nova_free_value(&target);
        return res;
    }

b_ordering:
    /* sorted · sort · min · max (key= · reverse=, min/max 는 여러 값도: max(a, b)) */
    if (expr->as.call.callee->kind == EXPR_VAR) {
        const char* nm = expr->as.call.callee->as.ident.start;
        int nl = expr->as.call.callee->as.ident.length;
        int which = (nl == 6 && memcmp(nm, "sorted", 6) == 0) ? 1 : (nl == 4 && memcmp(nm, "sort", 4) == 0) ? 2
                  : (nl == 3 && memcmp(nm, "min", 3) == 0) ? 3 : (nl == 3 && memcmp(nm, "max", 3) == 0) ? 4 : 0;
        if (which) {
            static const char* names[] = {"", "sorted", "sort", "min", "max"};
            NovaValue keyfn = nova_val_none();
            int reverse = 0, npos = 0;
            /* 인자 안에서 다시 재귀할 수 있으니 스택에는 조금만 (min(a, b, c, d) 까지), 많으면 힙 */
            NovaValue pos_buf[4];
            int pos_cap = expr->as.call.arg_count > 4 ? expr->as.call.arg_count : 4;
            NovaValue* pos = pos_cap > 4 ? (NovaValue*)malloc(sizeof(NovaValue) * (size_t)pos_cap) : pos_buf;
            if (!pos) {
                runtime_error(eval, expr->line, "Out of memory");
                return nova_val_none();
            }
            int bad = 0;
            for (int i = 0; i < expr->as.call.arg_count && !eval->had_error; i++) {
                const char* an = expr->as.call.arg_names ? expr->as.call.arg_names[i] : NULL;
                NovaValue v = eval_expr(eval, env, expr->as.call.args[i]);
                if (eval->had_error) {
                    nova_free_value(&v);
                    break;
                }
                if (an && strcmp(an, "key") == 0) {
                    nova_free_value(&keyfn);
                    keyfn = v;
                } else if (an && strcmp(an, "reverse") == 0 && which <= 2) {
                    reverse = is_truthy(v);
                    nova_free_value(&v);
                } else if (!an && npos < pos_cap) {
                    pos[npos++] = v;
                } else {
                    nova_free_value(&v);
                    bad = 1;
                }
            }
            NovaValue res = nova_val_none();
            if (!eval->had_error && npos == 1 && which != 2 && (pos[0].kind == VAL_STRING || pos[0].kind == VAL_DICT)) {
                /* sorted("cab") · max(dict): 글자 · 키의 목록으로 */
                NovaList* as_list = nova_value_as_list(pos[0]);
                if (as_list) {
                    nova_free_value(&pos[0]);
                    pos[0] = nova_val_list_take(as_list);
                }
            }
            if (!eval->had_error) {
                int many = (which >= 3 && npos >= 2);
                if (bad || npos == 0 || (!many && npos != 1)) {
                    char msg[96];
                    snprintf(msg, sizeof msg, "%s() got unexpected arguments", names[which]);
                    runtime_error(eval, expr->line, msg);
                } else if (!many && (pos[0].kind != VAL_LIST || !pos[0].as.list_val)) {
                    char msg[96];
                    snprintf(msg, sizeof msg, "%s() requires a list", names[which]);
                    runtime_error(eval, expr->line, msg);
                } else {
                    NovaList* src = many ? NULL : pos[0].as.list_val;
                    const NovaValue* items = many ? pos : src->items;
                    int n = many ? npos : src->count;
                    if (src) nova_list_retain(src); /* key 함수가 원본을 바꿔도 안전 */
                    if (n == 0 && which >= 3) {
                        runtime_error(eval, expr->line, which == 3 ? "min() of an empty list" : "max() of an empty list");
                    } else {
                        int at = which >= 3 && keyfn.kind == VAL_NONE ? number_extreme(items, n, which == 4) : -1;
                        if (at >= 0) res = items[at]; /* 숫자뿐이면 정렬 준비 (메모리 할당) 없이 */
                        int* order = at >= 0 ? NULL
                                   : keyed_order(eval, items, n, keyfn, which == 4 ? 1 : reverse, expr->line, names[which]);
                        if (order) {
                            if (which >= 3) {
                                /* max 는 거꾸로 정렬한 맨 앞 (안정 정렬이라 같은 값이면 먼저 나온 것) */
                                res = nova_clone_value(items[order[0]]);
                            } else {
                                NovaList* out = nova_list_new(n > 0 ? n : 1);
                                for (int i = 0; out && i < n; i++) nova_list_append(out, items[order[i]]);
                                if (!out) {
                                    runtime_error(eval, expr->line, "Out of memory sorting");
                                } else if (which == 1) {
                                    res = nova_val_list_take(out);
                                } else {
                                    /* sort(list): 원래 리스트를 바꾼다 */
                                    NovaValue tv = nova_clone_value(pos[0]);
                                    if (cow_prepare_target(eval, env, expr->as.call.args[0], &tv, expr->line)) {
                                        NovaList* dst = tv.as.list_val;
                                        nova_list_clear_items(dst);
                                        for (int i = 0; i < out->count; i++) nova_list_append(dst, out->items[i]);
                                    }
                                    nova_free_value(&tv);
                                    nova_list_release(out);
                                }
                            }
                            free(order);
                        }
                    }
                    if (src) nova_list_release(src);
                }
            }
            for (int i = 0; i < npos; i++) nova_free_value(&pos[i]);
            if (pos != pos_buf) free(pos);
            nova_free_value(&keyfn);
            return res;
        }
    }

b_math:
    /* Built-in: abs(n) / floor(n) / ceil(n) / round(n) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        ((expr->as.call.callee->as.ident.length == 3 &&
          memcmp(expr->as.call.callee->as.ident.start, "abs", 3) == 0) ||
         (expr->as.call.callee->as.ident.length == 5 &&
          (memcmp(expr->as.call.callee->as.ident.start, "floor", 5) == 0 ||
           memcmp(expr->as.call.callee->as.ident.start, "round", 5) == 0)) ||
         (expr->as.call.callee->as.ident.length == 4 &&
          memcmp(expr->as.call.callee->as.ident.start, "ceil", 4) == 0))) {
        const char* name = expr->as.call.callee->as.ident.start;
        int len = expr->as.call.callee->as.ident.length;
        int is_round = (len == 5 && memcmp(name, "round", 5) == 0);
        if (!(expr->as.call.arg_count == 1 || (is_round && expr->as.call.arg_count == 2))) {
            runtime_error(eval, expr->line, is_round ? "round() takes 1 or 2 arguments"
                                                     : "Math function takes 1 argument");
            return nova_val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return nova_val_none();
        }
        /* round(x, digits): 소수점 아래 자리수 (랩 타임 등) */
        double digits = 0;
        if (expr->as.call.arg_count == 2) {
            NovaValue d = eval_expr(eval, env, expr->as.call.args[1]);
            if (eval->had_error || d.kind != VAL_NUMBER) {
                if (!eval->had_error) runtime_error(eval, expr->line, "round() digits must be a number");
                nova_free_value(&d);
                nova_free_value(&target);
                return nova_val_none();
            }
            digits = d.as.number_val;
            if (digits < -15) digits = -15; /* round(1234, -2) = 1200 */
            if (digits > 15) digits = 15;
            digits = floor(digits);
        }
        NovaValue res = nova_val_none();
        if (target.kind != VAL_NUMBER) {
            runtime_error(eval, expr->line, "Math function requires a number");
        } else {
            double x = target.as.number_val;
            if (len == 3 && memcmp(name, "abs", 3) == 0) {
                res = nova_val_number(fabs(x));
            } else if (len == 5 && memcmp(name, "floor", 5) == 0) {
                res = nova_val_number(floor(x));
            } else if (len == 4 && memcmp(name, "ceil", 4) == 0) {
                res = nova_val_number(ceil(x));
            } else if (digits < 0) {
                double scale = pow(10.0, -digits);
                res = nova_val_number(round(x / scale) * scale);
            } else if (digits > 0) {
                double scale = pow(10.0, digits);
                res = nova_val_number(round(x * scale) / scale);
            } else {
                res = nova_val_number(round(x));
            }
        }
        nova_free_value(&target);
        return res;
    }

b_count:
    /* Built-in: count(list_or_str, needle[, start[, end]]) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 5 &&
        memcmp(expr->as.call.callee->as.ident.start, "count", 5) == 0) {
        int argc = expr->as.call.arg_count;
        if (argc < 2 || argc > 4) {
            runtime_error(eval, expr->line, "count() takes 2 to 4 arguments");
            return nova_val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return nova_val_none();
        }
        NovaValue needle = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&needle);
            nova_free_value(&target);
            return nova_val_none();
        }
        NovaValue res = nova_val_none();
        if (target.kind == VAL_LIST && target.as.list_val && target.as.list_val->ref_count > 0) {
            if (argc != 2) {
                runtime_error(eval, expr->line, "count() bounds are only supported for strings");
            } else {
                res = nova_val_number((double)list_count_value(target.as.list_val, needle));
            }
        } else if (target.kind == VAL_STRING) {
            if (needle.kind != VAL_STRING) {
                runtime_error(eval, expr->line, "count() on a string requires a string needle");
            } else {
                NovaValue start_value = nova_val_none();
                NovaValue end_value = nova_val_none();
                int has_start = argc >= 3;
                int has_end = argc == 4;
                if (has_start) start_value = eval_expr(eval, env, expr->as.call.args[2]);
                if (!eval->had_error && has_end) end_value = eval_expr(eval, env, expr->as.call.args[3]);
                if (!eval->had_error) {
                    int char_count = nova_utf8_count(target.as.string_val.chars,
                                                     target.as.string_val.length);
                    int start = 0, end = char_count;
                    if (normalize_string_search_bound(eval, expr->line, start_value,
                                                      has_start, char_count, 0, &start) &&
                        normalize_string_search_bound(eval, expr->line, end_value,
                                                      has_end, char_count, char_count, &end)) {
                        if (end < start) end = start;
                        int byte_start = nova_utf8_offset(target.as.string_val.chars,
                                                          target.as.string_val.length, start);
                        int byte_end = nova_utf8_offset(target.as.string_val.chars,
                                                        target.as.string_val.length, end);
                        const char* hay = target.as.string_val.chars
                            ? target.as.string_val.chars + byte_start : "";
                        res = nova_val_number((double)string_count_bytes(
                            hay, byte_end - byte_start,
                            needle.as.string_val.chars, needle.as.string_val.length));
                    }
                }
                nova_free_value(&end_value);
                nova_free_value(&start_value);
            }
        } else {
            runtime_error(eval, expr->line, "count() first argument must be a list or string");
        }
        nova_free_value(&needle);
        nova_free_value(&target);
        return res;
    }

b_find:
    /* Built-in: find(list_or_str, needle[, start[, end]]) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 4 &&
        memcmp(expr->as.call.callee->as.ident.start, "find", 4) == 0) {
        int argc = expr->as.call.arg_count;
        if (argc < 2 || argc > 4) {
            runtime_error(eval, expr->line, "find() takes 2 to 4 arguments");
            return nova_val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return nova_val_none();
        }
        NovaValue needle = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&needle);
            nova_free_value(&target);
            return nova_val_none();
        }
        NovaValue res = nova_val_none();
        if (target.kind == VAL_LIST && target.as.list_val && target.as.list_val->ref_count > 0) {
            if (argc != 2) {
                runtime_error(eval, expr->line, "find() bounds are only supported for strings");
            } else {
                res = nova_val_number((double)list_find_index(target.as.list_val, needle));
            }
        } else if (target.kind == VAL_STRING) {
            if (needle.kind != VAL_STRING) {
                runtime_error(eval, expr->line, "find() on a string requires a string needle");
            } else {
                NovaValue start_value = nova_val_none();
                NovaValue end_value = nova_val_none();
                int has_start = argc >= 3;
                int has_end = argc == 4;
                if (has_start) start_value = eval_expr(eval, env, expr->as.call.args[2]);
                if (!eval->had_error && has_end) end_value = eval_expr(eval, env, expr->as.call.args[3]);
                if (!eval->had_error) {
                    int char_count = nova_utf8_count(target.as.string_val.chars,
                                                     target.as.string_val.length);
                    int start = 0, end = char_count;
                    if (normalize_string_search_bound(eval, expr->line, start_value,
                                                      has_start, char_count, 0, &start) &&
                        normalize_string_search_bound(eval, expr->line, end_value,
                                                      has_end, char_count, char_count, &end)) {
                        if (end < start) end = start;
                        int byte_start = nova_utf8_offset(target.as.string_val.chars,
                                                          target.as.string_val.length, start);
                        int byte_end = nova_utf8_offset(target.as.string_val.chars,
                                                        target.as.string_val.length, end);
                        const char* hay = target.as.string_val.chars
                            ? target.as.string_val.chars + byte_start : "";
                        int at = string_find_bytes(
                            hay, byte_end - byte_start,
                            needle.as.string_val.chars, needle.as.string_val.length);
                        res = nova_val_number(at < 0 ? -1.0 :
                            (double)(start + nova_utf8_count(hay, at)));
                    }
                }
                nova_free_value(&end_value);
                nova_free_value(&start_value);
            }
        } else {
            runtime_error(eval, expr->line, "find() first argument must be a list or string");
        }
        nova_free_value(&needle);
        nova_free_value(&target);
        return res;
    }

b_repeat:
    /* Built-in: repeat(str, count) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 6 &&
        memcmp(expr->as.call.callee->as.ident.start, "repeat", 6) == 0) {
        if (expr->as.call.arg_count != 2) {
            runtime_error(eval, expr->line, "repeat() takes 2 arguments");
            return nova_val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return nova_val_none();
        }
        NovaValue cnt_val = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&cnt_val);
            nova_free_value(&target);
            return nova_val_none();
        }
        NovaValue res = nova_val_none();
        if (target.kind != VAL_STRING) {
            runtime_error(eval, expr->line, "repeat() first argument must be a string");
        } else if (cnt_val.kind != VAL_NUMBER) {
            runtime_error(eval, expr->line, "repeat() count must be a number");
        } else {
            long count = 0;
            if (!parse_nonneg_int_count(cnt_val.as.number_val, &count)) {
                runtime_error(eval, expr->line, "repeat() count must be a non-negative integer");
            } else {
                res = string_repeat_val(target.as.string_val.chars, target.as.string_val.length, count);
                if (res.kind != VAL_STRING) {
                    runtime_error(eval, expr->line, "repeat() failed (overflow or out of memory)");
                }
            }
        }
        nova_free_value(&cnt_val);
        nova_free_value(&target);
        return res;
    }

b_sum:
    /* Built-in: sum(list) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 3 &&
        memcmp(expr->as.call.callee->as.ident.start, "sum", 3) == 0) {
        if (expr->as.call.arg_count != 1) {
            runtime_error(eval, expr->line, "sum() takes 1 argument");
            return nova_val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return nova_val_none();
        }
        NovaValue res = nova_val_none();
        if (target.kind != VAL_LIST || !target.as.list_val || target.as.list_val->ref_count <= 0) {
            runtime_error(eval, expr->line, "sum() requires a list");
        } else {
            double acc = 0.0;
            int ok = 1;
            for (int i = 0; i < target.as.list_val->count; i++) {
                if (target.as.list_val->items[i].kind != VAL_NUMBER) {
                    ok = 0;
                    break;
                }
                acc += target.as.list_val->items[i].as.number_val;
            }
            if (!ok) {
                runtime_error(eval, expr->line, "sum() requires a list of numbers");
            } else {
                res = nova_val_number(acc);
            }
        }
        nova_free_value(&target);
        return res;
    }

b_len:
    /* Built-in: len(target) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 3 &&
        memcmp(expr->as.call.callee->as.ident.start, "len", 3) == 0) {
        if (expr->as.call.arg_count != 1) {
            runtime_error(eval, expr->line, "len() takes exactly 1 argument");
            return nova_val_none();
        }
        NovaValue target_tmp; /* 길이만 보므로 변수면 빌린다 */
        NovaValue target = *eval_arg_borrow(eval, env, expr->as.call.args[0], &target_tmp);
        if (eval->had_error) {
            nova_free_value(&target_tmp);
            return nova_val_none();
        }
        NovaValue res = nova_val_none();
        if (target.kind == VAL_LIST && target.as.list_val && target.as.list_val->ref_count > 0) {
            res = nova_val_number((double)target.as.list_val->count);
        } else if (target.kind == VAL_DICT && target.as.dict_val) {
            res = nova_val_number((double)target.as.dict_val->count);
        } else if (target.kind == VAL_STRING) {
            res = nova_val_number((double)nova_utf8_count(target.as.string_val.chars, target.as.string_val.length));
        } else {
            runtime_error(eval, expr->line, "len() requires a list, dict or string");
        }
        nova_free_value(&target_tmp);
        return res;
    }

b_push:
    /* Built-in: push(list, value) [CoW] */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 4 &&
        memcmp(expr->as.call.callee->as.ident.start, "push", 4) == 0) {
        if (expr->as.call.arg_count != 2) {
            runtime_error(eval, expr->line, "push() takes exactly 2 arguments");
            return nova_val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return nova_val_none();
        }
        NovaValue item = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&item);
            nova_free_value(&target);
            return nova_val_none();
        }
        if (target.kind != VAL_LIST || !target.as.list_val || target.as.list_val->ref_count <= 0) {
            runtime_error(eval, expr->line, "push() first argument must be a list");
        } else {
            const NovaExpr* arg0 = expr->as.call.args[0];
            if (!cow_prepare_target(eval, env, arg0, &target, expr->line)) {
                    nova_free_value(&item);
                    nova_free_value(&target);
                    return nova_val_none();
            }
            if (!nova_list_append(target.as.list_val, item)) {
                runtime_error(eval, expr->line, "Out of memory pushing to list");
            }
        }
        nova_free_value(&item);
        nova_free_value(&target);
        return nova_val_none();
    }

b_pop:
    /* Built-in: pop(list) [CoW] */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 3 &&
        memcmp(expr->as.call.callee->as.ident.start, "pop", 3) == 0) {
        int pargc = expr->as.call.arg_count;
        if (pargc < 1 || pargc > 3) {
            runtime_error(eval, expr->line, "pop() takes 1 to 3 arguments");
            return nova_val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return nova_val_none();
        }
        NovaValue popped = nova_val_none();
        if (pargc >= 2) {
            /* pop(list, i) · pop(dict, key[, 기본값]) */
            NovaValue key = eval_expr(eval, env, expr->as.call.args[1]);
            NovaValue dflt = (pargc == 3 && !eval->had_error) ? eval_expr(eval, env, expr->as.call.args[2]) : nova_val_none();
            if (eval->had_error) {
                /* 오류 */
            } else if (target.kind == VAL_DICT && target.as.dict_val) {
                if (nova_dict_find(target.as.dict_val, key) < 0) {
                    if (pargc == 3) popped = nova_clone_value(dflt);
                    else runtime_error(eval, expr->line, "pop(): key not found in dict");
                } else if (cow_prepare_target(eval, env, expr->as.call.args[0], &target, expr->line)) {
                    nova_dict_remove(target.as.dict_val, key, &popped);
                }
            } else if (target.kind == VAL_LIST && target.as.list_val && pargc == 2 && key.kind == VAL_NUMBER) {
                long i = 0;
                if (!resolve_index(target.as.list_val->count, key.as.number_val, &i)) {
                    runtime_error(eval, expr->line, "pop() index out of range");
                } else if (cow_prepare_target(eval, env, expr->as.call.args[0], &target, expr->line)) {
                    NovaList* list = target.as.list_val;
                    popped = list->items[i];
                    memmove(&list->items[i], &list->items[i + 1], sizeof(NovaValue) * (size_t)(list->count - i - 1));
                    list->count--;
                }
            } else {
                runtime_error(eval, expr->line, "pop() requires a list (index) or dict (key)");
            }
            nova_free_value(&dflt);
            nova_free_value(&key);
            nova_free_value(&target);
            return popped;
        }
        if (target.kind != VAL_LIST || !target.as.list_val || target.as.list_val->ref_count <= 0) {
            runtime_error(eval, expr->line, "pop() requires a list");
        } else if (target.as.list_val->count <= 0) {
            runtime_error(eval, expr->line, "pop() from an empty list");
        } else {
            const NovaExpr* arg0 = expr->as.call.args[0];
            if (!cow_prepare_target(eval, env, arg0, &target, expr->line)) {
                    nova_free_value(&target);
                    return nova_val_none();
            }
            NovaList* list = target.as.list_val;
            int last_idx = list->count - 1;
            popped = nova_clone_value(list->items[last_idx]);
            nova_free_value(&list->items[last_idx]);
            list->count--;
        }
        nova_free_value(&target);
        return popped;
    }

b_clear:
    /* Built-in: clear(list) [CoW] */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 5 &&
        memcmp(expr->as.call.callee->as.ident.start, "clear", 5) == 0) {
        if (expr->as.call.arg_count != 1) {
            runtime_error(eval, expr->line, "clear() takes exactly 1 argument");
            return nova_val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return nova_val_none();
        }
        if (target.kind == VAL_DICT && target.as.dict_val) {
            if (cow_prepare_target(eval, env, expr->as.call.args[0], &target, expr->line)) {
                nova_dict_clear(target.as.dict_val);
            }
        } else if (target.kind != VAL_LIST || !target.as.list_val || target.as.list_val->ref_count <= 0) {
            runtime_error(eval, expr->line, "clear() requires a list or dict");
        } else {
            const NovaExpr* arg0 = expr->as.call.args[0];
            if (!cow_prepare_target(eval, env, arg0, &target, expr->line)) {
                    nova_free_value(&target);
                    return nova_val_none();
            }
            nova_list_clear_items(target.as.list_val);
        }
        nova_free_value(&target);
        return nova_val_none();
    }

b_contains:
    /* Built-in: contains(list, value) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 8 &&
        memcmp(expr->as.call.callee->as.ident.start, "contains", 8) == 0) {
        if (expr->as.call.arg_count != 2) {
            runtime_error(eval, expr->line, "contains() takes exactly 2 arguments");
            return nova_val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return nova_val_none();
        }
        NovaValue item = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&item);
            nova_free_value(&target);
            return nova_val_none();
        }
        NovaValue res = nova_val_none();
        if (target.kind == VAL_DICT && target.as.dict_val) {
            res = nova_val_bool(nova_dict_find(target.as.dict_val, item) >= 0);
        } else if (target.kind != VAL_LIST || !target.as.list_val || target.as.list_val->ref_count <= 0) {
            runtime_error(eval, expr->line, "contains() first argument must be a list or dict");
        } else {
            res = nova_val_bool(list_contains_value(target.as.list_val, item));
        }
        nova_free_value(&item);
        nova_free_value(&target);
        return res;
    }

b_insert:
    /* Built-in: insert(list, index, value) [CoW] */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 6 &&
        memcmp(expr->as.call.callee->as.ident.start, "insert", 6) == 0) {
        if (expr->as.call.arg_count != 3) {
            runtime_error(eval, expr->line, "insert() takes exactly 3 arguments");
            return nova_val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return nova_val_none();
        }
        NovaValue idx_val = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&idx_val);
            nova_free_value(&target);
            return nova_val_none();
        }
        NovaValue item = eval_expr(eval, env, expr->as.call.args[2]);
        if (eval->had_error) {
            nova_free_value(&item);
            nova_free_value(&idx_val);
            nova_free_value(&target);
            return nova_val_none();
        }

        if (target.kind != VAL_LIST || !target.as.list_val || target.as.list_val->ref_count <= 0) {
            runtime_error(eval, expr->line, "insert() first argument must be a list");
        } else if (idx_val.kind != VAL_NUMBER) {
            runtime_error(eval, expr->line, "insert() index must be a number");
        } else {
            double raw = idx_val.as.number_val;
            long idx = dbl_to_long_sat(trunc(raw));
            NovaList* list = target.as.list_val;
            if (!isfinite(raw) || fabs(raw - (double)idx) >= 1e-12 || idx < 0 || idx > list->count) {
                runtime_error(eval, expr->line, "insert() index out of range");
            } else {
                const NovaExpr* arg0 = expr->as.call.args[0];
                if (!cow_prepare_target(eval, env, arg0, &target, expr->line)) {
                        nova_free_value(&item);
                        nova_free_value(&idx_val);
                        nova_free_value(&target);
                        return nova_val_none();
                }
                if (!nova_list_insert_at(target.as.list_val, (int)idx, item)) {
                    runtime_error(eval, expr->line, "Out of memory inserting into list");
                }
            }
        }

        nova_free_value(&item);
        nova_free_value(&idx_val);
        nova_free_value(&target);
        return nova_val_none();
    }

b_index:
    /* Built-in: index(list, value) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 5 &&
        memcmp(expr->as.call.callee->as.ident.start, "index", 5) == 0) {
        if (expr->as.call.arg_count != 2) {
            runtime_error(eval, expr->line, "index() takes exactly 2 arguments");
            return nova_val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return nova_val_none();
        }
        NovaValue item = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&item);
            nova_free_value(&target);
            return nova_val_none();
        }

        NovaValue res = nova_val_none();
        if (target.kind != VAL_LIST || !target.as.list_val || target.as.list_val->ref_count <= 0) {
            runtime_error(eval, expr->line, "index() first argument must be a list");
        } else {
            res = nova_val_number((double)list_find_index(target.as.list_val, item));
        }

        nova_free_value(&item);
        nova_free_value(&target);
        return res;
    }

b_remove:
    /* Built-in: remove(list, value) [CoW] */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 6 &&
        memcmp(expr->as.call.callee->as.ident.start, "remove", 6) == 0) {
        if (expr->as.call.arg_count != 2) {
            runtime_error(eval, expr->line, "remove() takes exactly 2 arguments");
            return nova_val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return nova_val_none();
        }
        NovaValue item = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&item);
            nova_free_value(&target);
            return nova_val_none();
        }

        NovaValue res = nova_val_none();
        if (target.kind == VAL_DICT && target.as.dict_val) {
            /* remove(dict, key): 없으면 아무것도 안 함 */
            if (nova_dict_find(target.as.dict_val, item) >= 0 &&
                cow_prepare_target(eval, env, expr->as.call.args[0], &target, expr->line)) {
                nova_dict_remove(target.as.dict_val, item, NULL);
            }
        } else if (target.kind != VAL_LIST || !target.as.list_val || target.as.list_val->ref_count <= 0) {
            runtime_error(eval, expr->line, "remove() first argument must be a list or dict");
        } else {
            const NovaExpr* arg0 = expr->as.call.args[0];
            if (!cow_prepare_target(eval, env, arg0, &target, expr->line)) {
                    nova_free_value(&item);
                    nova_free_value(&target);
                    return nova_val_none();
            }
            res = nova_val_bool(list_remove_value(target.as.list_val, item));
        }

        nova_free_value(&item);
        nova_free_value(&target);
        return res;
    }

b_slice:
    /* Built-in: slice(list_or_str, start[, end]) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 5 &&
        memcmp(expr->as.call.callee->as.ident.start, "slice", 5) == 0) {
        int argc = expr->as.call.arg_count;
        if (argc < 2 || argc > 3) {
            runtime_error(eval, expr->line, "slice() takes 2 or 3 arguments");
            return nova_val_none();
        }

        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return nova_val_none();
        }

        NovaValue start_val = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&start_val);
            nova_free_value(&target);
            return nova_val_none();
        }

        NovaValue end_val = nova_val_none();
        if (argc == 3) {
            end_val = eval_expr(eval, env, expr->as.call.args[2]);
            if (eval->had_error) {
                nova_free_value(&end_val);
                nova_free_value(&start_val);
                nova_free_value(&target);
                return nova_val_none();
            }
        }

        NovaValue res = nova_val_none();
        int is_list = (target.kind == VAL_LIST && target.as.list_val && target.as.list_val->ref_count > 0);
        int is_str = (target.kind == VAL_STRING);

        if (!is_list && !is_str) {
            runtime_error(eval, expr->line, "slice() first argument must be a list or string");
        } else if (start_val.kind != VAL_NUMBER || (argc == 3 && end_val.kind != VAL_NUMBER)) {
            runtime_error(eval, expr->line, "slice() start and end must be numbers");
        } else {
            double s_raw = start_val.as.number_val;
            long s_idx = dbl_to_long_sat(trunc(s_raw));
            int valid = isfinite(s_raw) && fabs(s_raw - (double)s_idx) < 1e-12;
            long e_idx = 0;
            if (valid && argc == 3) {
                double e_raw = end_val.as.number_val;
                e_idx = dbl_to_long_sat(trunc(e_raw));
                valid = isfinite(e_raw) && fabs(e_raw - (double)e_idx) < 1e-12;
            }

            if (!valid) {
                runtime_error(eval, expr->line, "slice() indices must be integers");
            } else if (is_list) {
                NovaList* sliced = list_slice(target.as.list_val, s_idx, e_idx, argc == 3);
                if (!sliced) {
                    runtime_error(eval, expr->line, "Out of memory slicing list");
                } else {
                    res = nova_val_list_take(sliced);
                }
            } else {
                res = string_slice_val(target.as.string_val.chars, target.as.string_val.length,
                                       s_idx, e_idx, argc == 3);
            }
        }

        if (argc == 3) {
            nova_free_value(&end_val);
        }
        nova_free_value(&start_val);
        nova_free_value(&target);
        return res;
    }

b_case:
    /* Built-in: upper(str) / lower(str) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 5 &&
        (memcmp(expr->as.call.callee->as.ident.start, "upper", 5) == 0 ||
         memcmp(expr->as.call.callee->as.ident.start, "lower", 5) == 0)) {
        const char* fn_name = expr->as.call.callee->as.ident.start;
        int to_upper = (memcmp(fn_name, "upper", 5) == 0);
        if (expr->as.call.arg_count != 1) {
            runtime_error(eval, expr->line, to_upper ? "upper() takes 1 argument" : "lower() takes 1 argument");
            return nova_val_none();
        }
        NovaValue target_tmp; /* 읽기만 하므로 변수면 빌린다 */
        NovaValue target = *eval_arg_borrow(eval, env, expr->as.call.args[0], &target_tmp);
        if (eval->had_error) {
            nova_free_value(&target_tmp);
            return nova_val_none();
        }
        NovaValue res = nova_val_none();
        if (target.kind != VAL_STRING) {
            runtime_error(eval, expr->line, to_upper ? "upper() requires a string" : "lower() requires a string");
        } else {
            res = string_case_val(target.as.string_val.chars, target.as.string_val.length, to_upper);
        }
        nova_free_value(&target_tmp);
        return res;
    }

b_trim:
    /* Built-in: trim(str[, chars]) / strip(str[, chars]) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        ((expr->as.call.callee->as.ident.length == 4 &&
          memcmp(expr->as.call.callee->as.ident.start, "trim", 4) == 0) ||
         (expr->as.call.callee->as.ident.length == 5 &&
          memcmp(expr->as.call.callee->as.ident.start, "strip", 5) == 0))) {
        int argc = expr->as.call.arg_count;
        if (argc < 1 || argc > 2) {
            runtime_error(eval, expr->line, "trim()/strip() takes 1 or 2 arguments");
            return nova_val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return nova_val_none();
        }
        NovaValue chars = nova_val_none();
        if (argc == 2) {
            chars = eval_expr(eval, env, expr->as.call.args[1]);
            if (eval->had_error) {
                nova_free_value(&chars);
                nova_free_value(&target);
                return nova_val_none();
            }
        }
        NovaValue res = nova_val_none();
        if (target.kind != VAL_STRING || (argc == 2 && chars.kind != VAL_STRING)) {
            runtime_error(eval, expr->line, "trim()/strip() requires strings");
        } else if (argc == 2) {
            res = string_strip_chars_val(target.as.string_val.chars,
                                         target.as.string_val.length,
                                         chars.as.string_val.chars,
                                         chars.as.string_val.length);
        } else {
            res = string_trim_val(target.as.string_val.chars, target.as.string_val.length);
        }
        nova_free_value(&chars);
        nova_free_value(&target);
        return res;
    }

b_pad:
    /* Built-in: pad_left(str, width[, fill]) / pad_right(...) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        ((expr->as.call.callee->as.ident.length == 8 &&
          memcmp(expr->as.call.callee->as.ident.start, "pad_left", 8) == 0) ||
         (expr->as.call.callee->as.ident.length == 9 &&
          memcmp(expr->as.call.callee->as.ident.start, "pad_right", 9) == 0))) {
        int is_left = expr->as.call.callee->as.ident.length == 8;
        int argc = expr->as.call.arg_count;
        if (argc < 2 || argc > 3) {
            runtime_error(eval, expr->line, "pad_left()/pad_right() takes 2 or 3 arguments");
            return nova_val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return nova_val_none();
        }
        NovaValue width_value = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&width_value);
            nova_free_value(&target);
            return nova_val_none();
        }
        NovaValue fill_value = argc == 3
            ? eval_expr(eval, env, expr->as.call.args[2])
            : nova_val_string_n(" ", 1);
        if (eval->had_error) {
            nova_free_value(&fill_value);
            nova_free_value(&width_value);
            nova_free_value(&target);
            return nova_val_none();
        }

        NovaValue res = nova_val_none();
        if (target.kind != VAL_STRING) {
            runtime_error(eval, expr->line, "pad_left()/pad_right() requires a string");
        } else if (width_value.kind != VAL_NUMBER ||
                   !isfinite(width_value.as.number_val) ||
                   trunc(width_value.as.number_val) != width_value.as.number_val ||
                   width_value.as.number_val < 0 ||
                   width_value.as.number_val > INT_MAX) {
            runtime_error(eval, expr->line, "Padding width must be a non-negative integer");
        } else if (fill_value.kind != VAL_STRING ||
                   nova_utf8_count(fill_value.as.string_val.chars,
                                   fill_value.as.string_val.length) != 1) {
            runtime_error(eval, expr->line, "Padding fill must be one character");
        } else {
            res = string_pad_val(target.as.string_val.chars,
                                 target.as.string_val.length,
                                 (int)width_value.as.number_val,
                                 fill_value.as.string_val.chars,
                                 fill_value.as.string_val.length,
                                 is_left);
            if (res.kind != VAL_STRING) {
                runtime_error(eval, expr->line, "Out of memory padding string");
            }
        }
        nova_free_value(&fill_value);
        nova_free_value(&width_value);
        nova_free_value(&target);
        return res;
    }

b_split:
    /* Built-in: split(str, sep) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 5 &&
        memcmp(expr->as.call.callee->as.ident.start, "split", 5) == 0) {
        if (expr->as.call.arg_count == 1 || expr->as.call.arg_count == 3) return eval_split_more(eval, env, expr);
        if (expr->as.call.arg_count != 2) {
            runtime_error(eval, expr->line, "split() takes a string, an optional separator and an optional limit");
            return nova_val_none();
        }
        /* 둘 다 읽기만 한다. 첫 인자는 둘째 인자가 아무것도 바꾸지 않을 때만 빌린다 */
        NovaValue target_tmp, sep_tmp;
        NovaValue target;
        if (expr_is_pure_leaf(expr->as.call.args[1])) {
            target = *eval_arg_borrow(eval, env, expr->as.call.args[0], &target_tmp);
        } else {
            target_tmp = eval_expr(eval, env, expr->as.call.args[0]);
            target = target_tmp;
        }
        if (eval->had_error) {
            nova_free_value(&target_tmp);
            return nova_val_none();
        }
        NovaValue sep = *eval_arg_borrow(eval, env, expr->as.call.args[1], &sep_tmp);
        if (eval->had_error) {
            nova_free_value(&sep_tmp);
            nova_free_value(&target_tmp);
            return nova_val_none();
        }
        NovaValue res = nova_val_none();
        if (target.kind != VAL_STRING || sep.kind != VAL_STRING) {
            runtime_error(eval, expr->line, "split() requires two strings");
        } else {
            NovaList* parts = string_split_list(
                target.as.string_val.chars, target.as.string_val.length,
                sep.as.string_val.chars, sep.as.string_val.length, -1);
            if (!parts) {
                runtime_error(eval, expr->line, "Out of memory splitting string");
            } else {
                res = nova_val_list_take(parts);
            }
        }
        nova_free_value(&sep_tmp);
        nova_free_value(&target_tmp);
        return res;
    }

b_replace:
    /* Built-in: replace(str, old, new) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 7 &&
        memcmp(expr->as.call.callee->as.ident.start, "replace", 7) == 0) {
        if (expr->as.call.arg_count != 3) {
            runtime_error(eval, expr->line, "replace() takes 3 arguments");
            return nova_val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return nova_val_none();
        }
        NovaValue old_v = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&old_v);
            nova_free_value(&target);
            return nova_val_none();
        }
        NovaValue new_v = eval_expr(eval, env, expr->as.call.args[2]);
        if (eval->had_error) {
            nova_free_value(&new_v);
            nova_free_value(&old_v);
            nova_free_value(&target);
            return nova_val_none();
        }

        NovaValue res = nova_val_none();
        if (target.kind != VAL_STRING || old_v.kind != VAL_STRING || new_v.kind != VAL_STRING) {
            runtime_error(eval, expr->line, "replace() requires three strings");
        } else {
            res = string_replace_val(
                target.as.string_val.chars, target.as.string_val.length,
                old_v.as.string_val.chars, old_v.as.string_val.length,
                new_v.as.string_val.chars, new_v.as.string_val.length);
            if (res.kind != VAL_STRING) {
                runtime_error(eval, expr->line, "Out of memory replacing substring");
            }
        }

        nova_free_value(&new_v);
        nova_free_value(&old_v);
        nova_free_value(&target);
        return res;
    }

b_join:
    /* Built-in: join(list, sep) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 4 &&
        memcmp(expr->as.call.callee->as.ident.start, "join", 4) == 0) {
        if (expr->as.call.arg_count != 2) {
            runtime_error(eval, expr->line, "join() takes 2 arguments");
            return nova_val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return nova_val_none();
        }
        NovaValue sep = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&sep);
            nova_free_value(&target);
            return nova_val_none();
        }

        NovaValue res = nova_val_none();
        if (target.kind != VAL_LIST || !target.as.list_val || target.as.list_val->ref_count <= 0) {
            runtime_error(eval, expr->line, "join() first argument must be a list");
        } else if (sep.kind != VAL_STRING) {
            runtime_error(eval, expr->line, "join() separator must be a string");
        } else {
            res = list_join_val(target.as.list_val, sep.as.string_val.chars, sep.as.string_val.length);
            if (res.kind != VAL_STRING) {
                runtime_error(eval, expr->line, "join() failed (unsupported item type or out of memory)");
            }
        }

        nova_free_value(&sep);
        nova_free_value(&target);
        return res;
    }

b_starts_with:
    /* Built-in: starts_with(str, prefix) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 11 &&
        memcmp(expr->as.call.callee->as.ident.start, "starts_with", 11) == 0) {
        if (expr->as.call.arg_count != 2) {
            runtime_error(eval, expr->line, "starts_with() takes 2 arguments");
            return nova_val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return nova_val_none();
        }
        NovaValue part = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&part);
            nova_free_value(&target);
            return nova_val_none();
        }

        NovaValue res = nova_val_none();
        if (target.kind != VAL_STRING || part.kind != VAL_STRING) {
            runtime_error(eval, expr->line, "starts_with() requires two strings");
        } else {
            res = nova_val_bool(string_starts_with_bytes(
                target.as.string_val.chars, target.as.string_val.length,
                part.as.string_val.chars, part.as.string_val.length));
        }

        nova_free_value(&part);
        nova_free_value(&target);
        return res;
    }

b_ends_with:
    /* Built-in: ends_with(str, suffix) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 9 &&
        memcmp(expr->as.call.callee->as.ident.start, "ends_with", 9) == 0) {
        if (expr->as.call.arg_count != 2) {
            runtime_error(eval, expr->line, "ends_with() takes 2 arguments");
            return nova_val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return nova_val_none();
        }
        NovaValue part = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&part);
            nova_free_value(&target);
            return nova_val_none();
        }

        NovaValue res = nova_val_none();
        if (target.kind != VAL_STRING || part.kind != VAL_STRING) {
            runtime_error(eval, expr->line, "ends_with() requires two strings");
        } else {
            res = nova_val_bool(string_ends_with_bytes(
                target.as.string_val.chars, target.as.string_val.length,
                part.as.string_val.chars, part.as.string_val.length));
        }

        nova_free_value(&part);
        nova_free_value(&target);
        return res;
    }

b_range:
    /* Built-in: range(stop) / range(start, stop) / range(start, stop, step) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 5 &&
        memcmp(expr->as.call.callee->as.ident.start, "range", 5) == 0) {
        int argc = expr->as.call.arg_count;
        if (argc < 1 || argc > 3) {
            runtime_error(eval, expr->line, "range() takes 1 to 3 arguments");
            return nova_val_none();
        }

        NovaValue raw_args[3];
        for (int i = 0; i < argc; i++) {
            raw_args[i] = eval_expr(eval, env, expr->as.call.args[i]);
            if (eval->had_error) {
                for (int j = 0; j <= i; j++) {
                    nova_free_value(&raw_args[j]);
                }
                return nova_val_none();
            }
        }

        int invalid_type = 0;
        for (int i = 0; i < argc; i++) {
            if (raw_args[i].kind != VAL_NUMBER || !isfinite(raw_args[i].as.number_val)) {
                invalid_type = 1;
                break;
            }
        }

        if (invalid_type) {
            for (int i = 0; i < argc; i++) {
                nova_free_value(&raw_args[i]);
            }
            runtime_error(eval, expr->line, "range() arguments must be finite numbers");
            return nova_val_none();
        }

        double start_d = 0.0;
        double stop_d = 0.0;
        double step_d = 1.0;

        if (argc == 1) {
            stop_d = raw_args[0].as.number_val;
        } else if (argc == 2) {
            start_d = raw_args[0].as.number_val;
            stop_d = raw_args[1].as.number_val;
        } else {
            start_d = raw_args[0].as.number_val;
            stop_d = raw_args[1].as.number_val;
            step_d = raw_args[2].as.number_val;
        }

        for (int i = 0; i < argc; i++) {
            nova_free_value(&raw_args[i]);
        }

        long start = dbl_to_long_sat(trunc(start_d));
        long stop = dbl_to_long_sat(trunc(stop_d));
        long step = dbl_to_long_sat(trunc(step_d));

        if (step == 0) {
            runtime_error(eval, expr->line, "range() step argument must not be zero");
            return nova_val_none();
        }

        /* 리스트로 만드는 range() 는 크기 제한 (안 그러면 range(10 ** 9) 한 줄로 메모리가 바닥난다).
           for i in range(...) 는 리스트를 안 만들고 돌아서 이 제한이 없다 */
        double count_d = step > 0 ? ((double)stop - (double)start) / (double)step
                                  : ((double)start - (double)stop) / (double)(-step);
        if (count_d > (double)NOVA_MAX_RANGE_ITEMS) {
            runtime_error(eval, expr->line, "range() is too large to make a list (use it directly in a for loop)");
            return nova_val_none();
        }

        NovaList* list = nova_list_new(8);
        if (!list) {
            runtime_error(eval, expr->line, "Out of memory allocating range list");
            return nova_val_none();
        }

        if (step > 0) {
            for (long cur = start; cur < stop;) {
                NovaValue item = nova_val_number((double)cur);
                if (!nova_list_append(list, item)) {
                    nova_free_value(&item);
                    nova_list_release(list);
                    runtime_error(eval, expr->line, "Out of memory appending to range list");
                    return nova_val_none();
                }
                nova_free_value(&item);
                if (cur > LONG_MAX - step) break;
                cur += step;
            }
        } else {
            for (long cur = start; cur > stop;) {
                NovaValue item = nova_val_number((double)cur);
                if (!nova_list_append(list, item)) {
                    nova_free_value(&item);
                    nova_list_release(list);
                    runtime_error(eval, expr->line, "Out of memory appending to range list");
                    return nova_val_none();
                }
                nova_free_value(&item);
                if (cur < LONG_MIN - step) break;
                cur += step;
            }
        }

        return nova_val_list_take(list);
    }

b_xor:
    /* Built-in: xor(a, b) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 3 &&
        memcmp(expr->as.call.callee->as.ident.start, "xor", 3) == 0) {
        if (expr->as.call.arg_count != 2) {
            runtime_error(eval, expr->line, "xor() takes exactly 2 arguments");
            return nova_val_none();
        }

        NovaValue a = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&a);
            return nova_val_none();
        }

        NovaValue b = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&b);
            nova_free_value(&a);
            return nova_val_none();
        }

        NovaValue res = nova_val_none();
        if (a.kind == VAL_BOOL && b.kind == VAL_BOOL) {
            res = nova_val_bool((a.as.bool_val ? 1 : 0) != (b.as.bool_val ? 1 : 0));
        } else if (a.kind == VAL_NUMBER && b.kind == VAL_NUMBER) {
            long ia = dbl_to_long_sat(trunc(a.as.number_val));
            long ib = dbl_to_long_sat(trunc(b.as.number_val));
            res = nova_val_number((double)(ia ^ ib));
        } else {
            runtime_error(eval, expr->line, "xor() requires two booleans or two numbers");
        }

        nova_free_value(&b);
        nova_free_value(&a);
        return res;
    }

    *handled = 0;
    return nova_val_none();
}

static NovaValue eval_call(NovaEvaluator* eval, NovaEnv* env, const NovaExpr* expr) {
    for (int i = 0; expr->as.call.arg_expansions && i < expr->as.call.arg_count; i++) {
        if (expr->as.call.arg_expansions[i] != NOVA_ARG_NORMAL) {
            return eval_call_with_expansions(eval, env, expr);
        }
    }

    /* 메서드 문법: xs.push(1) · s.upper() · d.keys() */
    if (expr->as.call.callee->kind == EXPR_GET_PROP) {
        NovaValue r;
        if (try_builtin_method(eval, env, expr, &r)) return r;
    }
    /* 내장 함수 이름이 아니면 아래 이름 비교 사슬(40개)을 건너뛴다. 결과는 이름마다 한 번만 계산해 기억 */
    if (expr->as.call.callee->kind == EXPR_VAR) {
        NovaExpr* cv = expr->as.call.callee;
        int bh = NOVA_HINT_LOAD(&cv->as.ident.builtin_hint);
        if (bh == 0) {
            bh = is_call_chain_builtin(cv->as.ident.start, cv->as.ident.length);
            bh = bh ? bh + NOVA_BUILTIN_HINT_BASE : 2;
            NOVA_HINT_STORE(&cv->as.ident.builtin_hint, bh);
        }
        if (bh == 2) goto generic_call;
    }
    {
        int builtin_handled = 0;
        NovaValue builtin_result = eval_call_builtin(eval, env, expr, &builtin_handled);
        if (builtin_handled) return builtin_result;
    }
generic_call:;
    NovaValue callee = eval_expr(eval, env, expr->as.call.callee);
    if (eval->had_error) {
        nova_free_value(&callee);
        return nova_val_none();
    }

    int argc = expr->as.call.arg_count;
    NovaValue args_buf[8]; /* 인자가 적으면 (거의 항상) 스택 배열 */
    NovaValue* args = NULL;
    int args_on_heap = argc > 8;
    if (argc > 0) {
        args = args_on_heap ? (NovaValue*)calloc((size_t)argc, sizeof(NovaValue)) : args_buf;
        if (!args) {
            nova_free_value(&callee);
            runtime_error(eval, expr->line, "Out of memory evaluating arguments");
            return nova_val_none();
        }
        for (int i = 0; i < argc; i++) {
            args[i] = eval_expr(eval, env, expr->as.call.args[i]);
            if (eval->had_error) {
                for (int j = 0; j <= i; j++) {
                    nova_free_value(&args[j]);
                }
                if (args_on_heap) free(args);
                nova_free_value(&callee);
                return nova_val_none();
            }
        }
    }

    /* 인자 값은 이 호출만 쓰는 임시 값이라 복사하지 않고 넘긴다 (steal) */
    NovaValue result = call_value_checked(eval, callee, argc, args, args,
                                          expr->as.call.arg_names,
                                          expr->as.call.arg_name_lengths,
                                          expr->line);

    for (int i = 0; i < argc; i++) {
        nova_free_value(&args[i]);
    }
    if (args_on_heap) free(args);
    nova_free_value(&callee);
    return result;
}

/* 덜 쓰는 식 종류는 eval_expr 밖으로 떼어 둔다 (eval_expr 가 작아야 자주 쓰는 길이 빨라진다) */
static NOVA_NOINLINE NovaValue eval_get_prop_expr(NovaEvaluator* eval, NovaEnv* env, const NovaExpr* expr) {
    if (expr->as.prop.target && expr->as.prop.target->kind == EXPR_SUPER) {
        /* super().m: 지금 클래스의 부모에서 m 을 찾아 self 에 묶는다 */
        const NovaExpr* sp = expr->as.prop.target;
        NovaValue cv = nova_val_none(), sv = nova_val_none(), result = nova_val_none();
        env_get_in_eval(eval, env, sp->as.super_ref.class_name, sp->as.super_ref.class_len, &cv);
        env_get_in_eval(eval, env, sp->as.super_ref.self_name, sp->as.super_ref.self_len, &sv);
        const NovaClass* owner = NULL;
        const NovaStmt* m = (cv.kind == VAL_CLASS && cv.as.class_val)
                                ? class_find_method_owner(cv.as.class_val->base, expr->as.prop.name_start,
                                                          expr->as.prop.name_length, &owner)
                                : NULL;
        if (!m || sv.kind != VAL_INSTANCE) {
            char msg[160];
            snprintf(msg, sizeof msg, "super() has no method '%.*s'", expr->as.prop.name_length, expr->as.prop.name_start);
            runtime_error(eval, expr->line, msg);
        } else {
            NovaValue fn = nova_val_func(m, owner->closure ? owner->closure : eval->globals);
            result = make_bound_method_value(sv, fn);
            nova_free_value(&fn);
        }
        nova_free_value(&cv);
        nova_free_value(&sv);
        return result;
    }
    NovaValue target = eval_expr(eval, env, expr->as.prop.target);
    if (eval->had_error) {
        nova_free_value(&target);
        return nova_val_none();
    }
    NovaValue result = nova_val_none();
    if (target.kind == VAL_CLASS && target.as.class_val) {
        /* Class.method: 묶지 않은 함수 (A.init(self, ...) 처럼 직접 부를 때) */
        const NovaClass* owner = NULL;
        const NovaStmt* m = class_find_method_owner(target.as.class_val, expr->as.prop.name_start,
                                                    expr->as.prop.name_length, &owner);
        if (m) {
            result = nova_val_func(m, owner->closure ? owner->closure : eval->globals);
        } else if (class_find_var(target.as.class_val, expr->as.prop.name_start, expr->as.prop.name_length)) {
            result = nova_clone_value(*class_find_var(target.as.class_val, expr->as.prop.name_start,
                                                      expr->as.prop.name_length));
        } else {
            char msg[160];
            snprintf(msg, sizeof msg, "Class has no method or variable '%.*s'", expr->as.prop.name_length, expr->as.prop.name_start);
            runtime_error(eval, expr->line, msg);
        }
        nova_free_value(&target);
        return result;
    }
    if (target.kind == VAL_DICT && target.as.dict_val) {
        /* d.name == d["name"] (enum · 설정 dict 용) */
        NovaValue k = nova_val_string_n(expr->as.prop.name_start, expr->as.prop.name_length);
        NovaValue* hit = nova_dict_get(target.as.dict_val, k);
        nova_free_value(&k);
        if (hit) {
            result = nova_clone_value(*hit);
        } else {
            char msg[160];
            snprintf(msg, sizeof msg, "Key not found in dict: \"%.*s\"", expr->as.prop.name_length, expr->as.prop.name_start);
            runtime_error(eval, expr->line, msg);
        }
        nova_free_value(&target);
        return result;
    }
    if (target.kind == VAL_INSTANCE && target.as.instance_val) {
        NovaInstance* inst = target.as.instance_val;
        int idx = instance_find_prop_hinted(inst, expr->as.prop.name_start, expr->as.prop.name_length,
                                            &((NovaExpr*)expr)->as.prop.prop_hint);
        if (idx >= 0) {
            result = nova_clone_value(inst->prop_values[idx]);
            nova_free_value(&target);
            return result;
        }
    }
    instance_get_prop_or_method(eval, target, expr->as.prop.name_start,
                                expr->as.prop.name_length, &result, expr->line);
    nova_free_value(&target);
    return result;
}

static NOVA_NOINLINE NovaValue eval_slice_expr(NovaEvaluator* eval, NovaEnv* env, const NovaExpr* expr) {
    NovaValue target = eval_expr(eval, env, expr->as.slice.target);
    double parts[3] = {0, 0, 1};
    int given[3] = {0, 0, 0};
    NovaExpr* pe[3] = {expr->as.slice.start, expr->as.slice.end, expr->as.slice.step};
    for (int k = 0; k < 3 && !eval->had_error; k++) {
        if (!pe[k]) continue;
        NovaValue v = eval_expr(eval, env, pe[k]);
        if (!eval->had_error && (v.kind != VAL_NUMBER || !isfinite(v.as.number_val))) {
            runtime_error(eval, expr->line, "Slice indices must be numbers");
        }
        if (!eval->had_error) {
            parts[k] = trunc(v.as.number_val);
            given[k] = 1;
        }
        nova_free_value(&v);
    }
    NovaValue res = nova_val_none();
    if (!eval->had_error) {
        int is_str = target.kind == VAL_STRING;
        if (!is_str && (target.kind != VAL_LIST || !target.as.list_val)) {
            runtime_error(eval, expr->line, "Slicing requires a list or string");
        } else if (parts[2] == 0) {
            runtime_error(eval, expr->line, "Slice step must not be zero");
        } else {
            const char* chars = is_str ? target.as.string_val.chars : NULL;
            int blen = is_str ? target.as.string_val.length : 0;
            long n = is_str ? nova_utf8_count(chars, blen) : target.as.list_val->count;
            long step = dbl_to_long_sat(parts[2]);
            /* 길이보다 큰 걸음은 결과가 같다 (첫 원소만). 잘라 두면 i += step 이 넘치지 않는다 */
            if (step > n + 1) step = n + 1;
            if (step < -(n + 1)) step = -(n + 1);
            /* Python 과 같은 경계 처리 */
            long lo, hi;
            long st = given[0] ? dbl_to_long_sat(parts[0]) : (step > 0 ? 0 : n - 1);
            long en = given[1] ? dbl_to_long_sat(parts[1]) : (step > 0 ? n : -n - 1);
            if (given[0] && st < 0) st += n;
            if (given[1] && en < 0) en += n;
            if (step > 0) {
                lo = st < 0 ? 0 : st > n ? n : st;
                hi = en < 0 ? 0 : en > n ? n : en;
            } else {
                lo = st < -1 ? -1 : st > n - 1 ? n - 1 : st;
                hi = en < -1 ? -1 : en > n - 1 ? n - 1 : en;
            }
            if (is_str) {
                NovaStrBuf sb;
                nova_sb_init(&sb);
                if (step > 0 && lo < hi) {
                    /* 앞에서부터 한 번만 훑는다 */
                    int at = nova_utf8_offset(chars, blen, (int)lo);
                    if (step == 1) {
                        nova_sb_append(&sb, chars + at, nova_utf8_offset(chars + at, blen - at, (int)(hi - lo)));
                    } else {
                        for (long i = lo; i < hi; i += step) {
                            nova_sb_append(&sb, chars + at, nova_utf8_char_len(chars, blen, at));
                            at += nova_utf8_offset(chars + at, blen - at, (int)step);
                        }
                    }
                } else if (step < 0 && lo > hi) {
                    /* 뒤로 갈 때는 글자가 시작하는 자리를 적어 둔다 (전부 한 바이트면 번호가 곧 자리) */
                    int* starts = n == blen ? NULL : (int*)malloc(sizeof(int) * (size_t)n);
                    if (n != blen && !starts) sb.failed = 1;
                    for (int i = 0, at = 0; starts && i < n; i++) {
                        starts[i] = at;
                        at += nova_utf8_char_len(chars, blen, at);
                    }
                    for (long i = lo; !sb.failed && i > hi; i += step) {
                        int at = starts ? starts[i] : (int)i;
                        nova_sb_append(&sb, chars + at, nova_utf8_char_len(chars, blen, at));
                    }
                    free(starts);
                }
                int outn = 0;
                char* t = nova_sb_take(&sb, &outn);
                res = t ? nova_val_string_n(t, outn) : nova_val_none();
                free(t);
            } else {
                NovaList* out = nova_list_new(4);
                for (long i = lo; out && (step > 0 ? i < hi : i > hi); i += step) {
                    nova_list_append(out, target.as.list_val->items[i]);
                }
                res = out ? nova_val_list_take(out) : nova_val_none();
            }
        }
    }
    nova_free_value(&target);
    return res;
}

static NOVA_NOINLINE NovaValue eval_listcomp_expr(NovaEvaluator* eval, NovaEnv* env, const NovaExpr* expr) {
    NovaValue it = eval_expr(eval, env, expr->as.listcomp.iter);
    if (eval->had_error) {
        nova_free_value(&it);
        return nova_val_none();
    }
    /* 도는 대상: 리스트 · dict(키) · 문자열(글자) */
    NovaList* src = NULL;
    if (it.kind == VAL_LIST && it.as.list_val) {
        src = nova_list_retain(it.as.list_val);
    } else if (it.kind == VAL_DICT && it.as.dict_val) {
        src = nova_list_new(it.as.dict_val->count + 1);
        for (int i = 0; src && i < it.as.dict_val->count; i++) nova_list_append(src, it.as.dict_val->keys[i]);
    } else if (it.kind == VAL_STRING) {
        const char* cs = it.as.string_val.chars;
        int bl = it.as.string_val.length;
        src = nova_list_new(bl + 1);
        for (int i = 0; src && i < bl;) {
            int cl = nova_utf8_char_len(cs, bl, i);
            NovaValue ch = nova_val_string_n(cs + i, cl);
            nova_list_append(src, ch);
            nova_free_value(&ch);
            i += cl;
        }
    }
    nova_free_value(&it);
    if (!src) {
        runtime_error(eval, expr->line, "List comprehension needs a list, dict or string");
        return nova_val_none();
    }
    /* 반복 변수는 안쪽 범위에 (밖의 같은 이름을 덮어쓰지 않음, Python 3 과 같음) */
    NovaEnv* scope = nova_env_new(env);
    const NovaExpr* key_expr = expr->as.listcomp.key;
    NovaDict* out_dict = key_expr ? nova_dict_new() : NULL;
    NovaList* out = nova_list_new(src->count > 0 ? src->count : 1);
    int nv = expr->as.listcomp.var_count;
    for (int i = 0; scope && out && i < src->count && !eval->had_error; i++) {
        NovaValue item = src->items[i];
        if (nv == 1) {
            env_set_local(scope, expr->as.listcomp.vars[0], expr->as.listcomp.var_lens[0], item);
        } else if (item.kind == VAL_LIST && item.as.list_val && item.as.list_val->count == nv) {
            for (int k = 0; k < nv; k++) {
                env_set_local(scope, expr->as.listcomp.vars[k], expr->as.listcomp.var_lens[k], item.as.list_val->items[k]);
            }
        } else {
            runtime_error(eval, expr->line, "List comprehension cannot unpack item");
            break;
        }
        if (expr->as.listcomp.cond) {
            NovaValue c = eval_expr(eval, scope, expr->as.listcomp.cond);
            int keep = !eval->had_error && is_truthy(c);
            nova_free_value(&c);
            if (!keep) continue;
        }
        if (key_expr) {
            /* {키: 값 for ...}: 키를 먼저 계산 (Python 과 같음) */
            NovaValue kv = eval_expr(eval, scope, key_expr);
            if (eval->had_error) {
                nova_free_value(&kv);
                break;
            }
            if (!nova_dict_key_ok(kv)) {
                nova_free_value(&kv);
                runtime_error(eval, expr->line, "Dict keys must be strings, numbers, True/False or None");
                break;
            }
            NovaValue vv = eval_expr(eval, scope, expr->as.listcomp.elem);
            if (!eval->had_error && out_dict && !nova_dict_set(out_dict, kv, vv)) {
                runtime_error(eval, expr->line, "Out of memory in dict comprehension");
            }
            nova_free_value(&kv);
            nova_free_value(&vv);
            continue;
        }
        NovaValue v = eval_expr(eval, scope, expr->as.listcomp.elem);
        if (!eval->had_error) nova_list_append(out, v);
        nova_free_value(&v);
    }
    nova_list_release(src);
    if (scope) nova_env_release(scope);
    if (key_expr) {
        if (out) nova_list_release(out);
        if (!out_dict || !scope || eval->had_error) {
            nova_dict_release(out_dict);
            if (!eval->had_error) runtime_error(eval, expr->line, "Out of memory in dict comprehension");
            return nova_val_none();
        }
        return nova_val_dict_take(out_dict);
    }
    if (!out || !scope || eval->had_error) {
        if (out) nova_list_release(out);
        if (!eval->had_error) runtime_error(eval, expr->line, "Out of memory in list comprehension");
        return nova_val_none();
    }
    return nova_val_list_take(out);
}

static NOVA_NOINLINE NovaValue eval_fstring_expr(NovaEvaluator* eval, NovaEnv* env, const NovaExpr* expr) {
    NovaStrBuf sb;
    nova_sb_init(&sb);
    for (int i = 0; i < expr->as.fstring.count && !eval->had_error; i++) {
        NovaValue v = eval_expr(eval, env, expr->as.fstring.parts[i]);
        if (eval->had_error) {
            nova_free_value(&v);
            break;
        }
        const char* spec = expr->as.fstring.specs[i];
        if (spec) {
            if (!format_with_spec(&sb, v, spec)) {
                char msg[160];
                snprintf(msg, sizeof msg, "Bad format spec ':%.60s' for a %s", spec, type_name_of_value(v));
                runtime_error(eval, expr->line, msg);
            }
        } else {
            value_append(&sb, v, 0, 0);
        }
        nova_free_value(&v);
    }
    int n = 0;
    char* text = nova_sb_take(&sb, &n);
    if (eval->had_error || !text) {
        free(text);
        if (!eval->had_error) runtime_error(eval, expr->line, "Out of memory in f-string");
        return nova_val_none();
    }
    NovaValue out = nova_val_string_n(text, n);
    free(text);
    return out;
}

static NOVA_NOINLINE NovaValue eval_dict_expr(NovaEvaluator* eval, NovaEnv* env, const NovaExpr* expr) {
    NovaDict* d = nova_dict_new();
    if (!d) {
        runtime_error(eval, expr->line, "Out of memory allocating dict");
        return nova_val_none();
    }
    for (int i = 0; i + 1 < expr->as.list_literal.count; i += 2) {
        NovaValue k = eval_expr(eval, env, expr->as.list_literal.items[i]);
        NovaValue v = eval->had_error ? nova_val_none() : eval_expr(eval, env, expr->as.list_literal.items[i + 1]);
        if (!eval->had_error && !nova_dict_key_ok(k)) {
            runtime_error(eval, expr->line, "Dict keys must be strings, numbers, True/False or None");
        }
        if (!eval->had_error && !nova_dict_set(d, k, v)) {
            runtime_error(eval, expr->line, "Out of memory in dict");
        }
        nova_free_value(&k);
        nova_free_value(&v);
        if (eval->had_error) {
            nova_dict_release(d);
            return nova_val_none();
        }
    }
    return nova_val_dict_take(d);
}

/* 값[인덱스] 읽기 (리스트 · 딕셔너리 · 문자열). 식 실행기와 바이트코드가 같이 쓴다 */
static NovaValue index_get_value(NovaEvaluator* eval, const NovaValue* target, NovaValue idx_val, int line) {
    NovaValue result = nova_val_none();
    if (target->kind == VAL_LIST && target->as.list_val && target->as.list_val->ref_count > 0) {
        if (idx_val.kind != VAL_NUMBER) {
            runtime_error(eval, line, "List index must be a number");
        } else {
            long idx = 0;
            if (!resolve_index(target->as.list_val->count, idx_val.as.number_val, &idx)) {
                runtime_error(eval, line, "List index out of range");
            } else {
                result = nova_clone_value(target->as.list_val->items[idx]);
            }
        }
    } else if (target->kind == VAL_DICT && target->as.dict_val) {
        NovaValue* hit = nova_dict_get(target->as.dict_val, idx_val);
        if (hit) {
            result = nova_clone_value(*hit);
        } else {
            NovaStrBuf kb;
            nova_sb_init(&kb);
            nova_sb_append_cstr(&kb, "Key not found in dict: ");
            value_append(&kb, idx_val, 1, 0);
            char* msg = nova_sb_take(&kb, NULL);
            runtime_error(eval, line, msg ? msg : "Key not found in dict");
            free(msg);
        }
    } else if (target->kind == VAL_STRING) {
        if (idx_val.kind != VAL_NUMBER) {
            runtime_error(eval, line, "String index must be a number");
        } else {
            long idx = 0;
            const char* chars = target->as.string_val.chars;
            int blen = target->as.string_val.length;
            /* 앞에서부터 세는 번호는 글자 수를 미리 다 셀 필요가 없다 (글자 수 <= 바이트 수) */
            int from_end = idx_val.as.number_val < 0;
            int ok = resolve_index(from_end ? nova_utf8_count(chars, blen) : blen, idx_val.as.number_val, &idx);
            int at = ok ? nova_utf8_offset(chars, blen, (int)idx) : 0;
            if (!ok || at >= blen) {
                runtime_error(eval, line, "String index out of range");
            } else {
                /* 글자 단위 (한글 한 글자 = 3 바이트) */
                result = nova_val_string_n(chars ? chars + at : "", nova_utf8_char_len(chars, blen, at));
            }
        }
    } else {
        runtime_error(eval, line, "Index operator requires a list, dict or string");
    }

    return result;
}

static NovaValue eval_expr(NovaEvaluator* eval, NovaEnv* env, const NovaExpr* expr) {
    if (!expr || eval->had_error) {
        return nova_val_none();
    }

    switch (expr->kind) {
        case EXPR_LITERAL_NUMBER:
            return nova_val_number(expr->as.number_val);
        case EXPR_LITERAL_STRING:
            return string_unescape_val(expr->as.string_val.start, expr->as.string_val.length);
        case EXPR_LITERAL_BOOL:
            return nova_val_bool(expr->as.bool_val);
        case EXPR_LITERAL_NONE:
            return nova_val_none();
        case EXPR_RUNTIME_VALUE:
            return expr->as.runtime_value
                ? nova_clone_value(*expr->as.runtime_value)
                : nova_val_none();
        case EXPR_VAR: {
            NovaValue out;
            if (!env_get_var_cached(eval, env, (NovaExpr*)expr, &out)) {
                runtime_errorf(eval, expr->line, "Undefined variable '%.*s'", expr->as.ident.length, expr->as.ident.start);
                return nova_val_none();
            }
            return out;
        }
        case EXPR_SUPER:
            runtime_error(eval, expr->line, "Use super().method(...)");
            return nova_val_none();
        case EXPR_LISTCOMP:
            return eval_listcomp_expr(eval, env, expr);
        case EXPR_FSTRING:
            return eval_fstring_expr(eval, env, expr);
        case EXPR_SLICE:
            return eval_slice_expr(eval, env, expr);
        case EXPR_DICT:
            return eval_dict_expr(eval, env, expr);
        case EXPR_LIST: {
            int n = expr->as.list_literal.count;
            NovaList* list = nova_list_new(n > 0 ? n : 4);
            if (!list) {
                runtime_error(eval, expr->line, "Out of memory allocating list");
                return nova_val_none();
            }

            for (int i = 0; i < n; i++) {
                NovaValue elem = eval_expr(eval, env, expr->as.list_literal.items[i]);
                if (eval->had_error) {
                    nova_free_value(&elem);
                    nova_list_release(list);
                    return nova_val_none();
                }
                if (!nova_list_append(list, elem)) {
                    nova_free_value(&elem);
                    nova_list_release(list);
                    runtime_error(eval, expr->line, "Out of memory appending list element");
                    return nova_val_none();
                }
                nova_free_value(&elem);
            }

            return nova_val_list_take(list);
        }
        case EXPR_INDEX: {
            NovaValue target = eval_expr(eval, env, expr->as.index.target);
            if (eval->had_error) {
                nova_free_value(&target);
                return nova_val_none();
            }

            NovaValue idx_val = eval_expr(eval, env, expr->as.index.index);
            if (eval->had_error) {
                nova_free_value(&idx_val);
                nova_free_value(&target);
                return nova_val_none();
            }

            NovaValue result = index_get_value(eval, &target, idx_val, expr->line);
            nova_free_value(&idx_val);
            nova_free_value(&target);
            return result;
        }
        case EXPR_GET_PROP:
            return eval_get_prop_expr(eval, env, expr);
        case EXPR_UNARY: {
            NovaValue right = eval_expr(eval, env, expr->as.unary.right);
            if (eval->had_error) { /* 안쪽 오류를 '-' 오류로 덮어쓰지 않는다 */
                nova_free_value(&right);
                return nova_val_none();
            }
            NovaValue res = nova_val_none();
            if (expr->as.unary.op == TOK_NOT) {
                res = nova_val_bool(!is_truthy(right));
            } else if (expr->as.unary.op == TOK_MINUS) {
                if (right.kind == VAL_NUMBER) res = nova_val_number(-right.as.number_val);
                else runtime_error(eval, expr->line, "Unary '-' requires a number");
            } else if (expr->as.unary.op == TOK_TILDE) {
                if (right.kind == VAL_NUMBER && double_fits_i64(right.as.number_val))
                    res = nova_val_number((double)(~(long long)right.as.number_val));
                else if (right.kind == VAL_NUMBER) runtime_error(eval, expr->line, "Bitwise operand is too large");
                else runtime_error(eval, expr->line, "Unary '~' requires a number");
            } else if (expr->as.unary.op == TOK_PLUS) {
                if (right.kind == VAL_NUMBER) res = nova_val_number(+right.as.number_val);
                else runtime_error(eval, expr->line, "Unary '+' requires a number");
            }
            nova_free_value(&right);
            return res;
        }
        case EXPR_BINARY:
            return eval_binary(eval, env, expr);
        case EXPR_CHAINED_CMP:
            return eval_chained_cmp(eval, env, expr);
        case EXPR_CALL:
            return eval_call(eval, env, expr);
        case EXPR_TERNARY: {
            NovaValue cond = eval_expr(eval, env, expr->as.ternary.cond);
            if (eval->had_error) {
                nova_free_value(&cond);
                return nova_val_none();
            }
            int take_then = is_truthy(cond);
            nova_free_value(&cond);

            if (take_then) {
                return eval_expr(eval, env, expr->as.ternary.then_expr);
            }
            return eval_expr(eval, env, expr->as.ternary.else_expr);
        }
        case EXPR_LAMBDA: {
            NovaValue fn;
            memset(&fn, 0, sizeof(fn));
            fn.kind = VAL_FUNC;
            fn.as.func_val.decl = (const NovaStmt*)expr;
            nova_func_decl_retain(fn.as.func_val.decl);
            fn.as.func_val.closure = env;
            if (env) {
                env->ref_count++;
            }
            return fn;
        }
    }

    return nova_val_none();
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

static NovaExecResult exec_flow(NovaFlowKind flow, NovaValue v) {
    NovaExecResult r;
    r.flow = flow;
    r.value = v;
    return r;
}

static int call_has_named_args(const NovaExpr* call) {
    if (!call->as.call.arg_names) return 0;
    for (int i = 0; i < call->as.call.arg_count; i++) {
        if (call->as.call.arg_names[i]) return 1;
    }
    return 0;
}

/* for 변수 in range(a[, b[, c]]) 를 리스트 없이 실행 */
static NOVA_NOINLINE NovaExecResult exec_for_lazy_range(NovaEvaluator* eval, NovaEnv* env,
                                                         const NovaStmt* stmt, const NovaExpr* call) {
    double a[3] = {0, 0, 1};
    int argc = call->as.call.arg_count;
    for (int i = 0; i < argc; i++) {
        NovaValue v = eval_expr(eval, env, call->as.call.args[i]);
        if (eval->had_error) {
            nova_free_value(&v);
            return exec_normal(nova_val_none());
        }
        if (v.kind != VAL_NUMBER || !isfinite(v.as.number_val)) {
            nova_free_value(&v);
            runtime_error(eval, stmt->line, "range() arguments must be finite numbers");
            return exec_normal(nova_val_none());
        }
        a[i] = trunc(v.as.number_val);
        nova_free_value(&v);
    }
    double start = argc == 1 ? 0 : a[0];
    double stop = argc == 1 ? a[0] : a[1];
    double step = argc == 3 ? a[2] : 1;
    if (step == 0) {
        runtime_error(eval, stmt->line, "range() step argument must not be zero");
        return exec_normal(nova_val_none());
    }

    NovaExecResult final_res = exec_normal(nova_val_none());
    NovaEnv* loop_var_env = resolve_target_env_for_name(
        eval, env, stmt->as.for_stmt.var_start, stmt->as.for_stmt.var_length);
    /* double 로 센다: 정수는 2^53 까지 정확하고, long 이 32 비트인 윈도우에서도 같게 돈다 */
    for (double cur = start; step > 0 ? cur < stop : cur > stop; cur += step) {
        if (eval->had_error) break;
        env_set_number_hint(loop_var_env, stmt->as.for_stmt.var_start, stmt->as.for_stmt.var_length,
                            (int*)&stmt->as.for_stmt.slot_hint, cur);
        NovaExecResult r = exec_stmt(eval, env, stmt->as.for_stmt.body);
        if (r.flow == FLOW_RETURN) {
            final_res = r;
            break;
        }
        nova_free_value(&r.value);
        if (r.flow == FLOW_BREAK) break;
    }
    return final_res;
}

/* 변수 대입 (x = ... / x += ...). 반복문 안에서 가장 자주 오는 문장이라 exec_stmt 가 큰 exec_stmt_slow 를 거치지 않고 바로 부른다 */
static int compound_values(NovaEvaluator* eval, NovaTokenType op, NovaValue cur, NovaValue rhs, int line, NovaValue* out);

/* 인덱스 대입의 나머지 (대상 · 인덱스 · 값은 계산됨, 셋 다 가져간다). 원래 실행기와 바이트코드가 같이 쓴다 */
static NOVA_NOINLINE void index_assign_computed(NovaEvaluator* eval, NovaEnv* env, const NovaStmt* stmt,
                                                NovaValue target, NovaValue idx_val, NovaValue rhs) {

    if (target.kind == VAL_DICT && target.as.dict_val) {
        /* d[k] = v · d[k] += v */
        const NovaExpr* t_expr = stmt->as.index_assign.target;
        if (!nova_dict_key_ok(idx_val)) {
            runtime_error(eval, stmt->line, "Dict keys must be strings, numbers, True/False or None");
        } else if (cow_prepare_target(eval, env, t_expr, &target, stmt->line)) {
            NovaDict* d = target.as.dict_val;
            if (stmt->as.index_assign.op == TOK_ASSIGN) {
                if (!nova_dict_set(d, idx_val, rhs)) runtime_error(eval, stmt->line, "Out of memory in dict");
            } else {
                NovaValue* cur = nova_dict_get(d, idx_val);
                if (!cur) {
                    runtime_error(eval, stmt->line, "Key not found in dict (compound assignment)");
                } else {
                    NovaValue next_item = nova_val_none();
                    if (compound_values(eval, stmt->as.index_assign.op, *cur, rhs, stmt->line, &next_item)) {
                        nova_free_value(cur);
                        *cur = next_item;
                    } else {
                        nova_free_value(&next_item);
                    }
                }
            }
        }
    } else if (target.kind != VAL_LIST || !target.as.list_val || target.as.list_val->ref_count <= 0) {
        runtime_error(eval, stmt->line, "Index assignment requires a list or dict");
    } else if (idx_val.kind != VAL_NUMBER) {
        runtime_error(eval, stmt->line, "List index must be a number");
    } else {
        long idx = 0;
        if (!resolve_index(target.as.list_val->count, idx_val.as.number_val, &idx)) {
            runtime_error(eval, stmt->line, "List index out of range");
        } else {
            const NovaExpr* t_expr = stmt->as.index_assign.target;
            if (!cow_prepare_target(eval, env, t_expr, &target, stmt->line)) {
                    nova_free_value(&rhs);
                    nova_free_value(&idx_val);
                    nova_free_value(&target);
                    return;
            }

            NovaList* list = target.as.list_val;
            if (stmt->as.index_assign.op == TOK_ASSIGN) {
                NovaValue next_item = nova_clone_value(rhs);
                nova_free_value(&list->items[idx]);
                list->items[idx] = next_item;
            } else {
                NovaValue next_item = nova_val_none();
                if (compound_values(eval, stmt->as.index_assign.op,
                                          list->items[idx], rhs, stmt->line, &next_item)) {
                    nova_free_value(&list->items[idx]);
                    list->items[idx] = next_item;
                } else {
                    nova_free_value(&next_item);
                }
            }
        }
    }

    nova_free_value(&rhs);
    nova_free_value(&idx_val);
    nova_free_value(&target);
}

/* 속성 · 원소의 a op= b (둘 다 빌린 값): += 는 변수처럼 문자열 · 리스트도 잇는다. 되면 1 */
static int compound_values(NovaEvaluator* eval, NovaTokenType op, NovaValue cur, NovaValue rhs, int line, NovaValue* out) {
    if (op == TOK_PLUS_EQ && cur.kind == VAL_STRING && rhs.kind == VAL_STRING) {
        *out = string_concat_val(cur.as.string_val.chars, cur.as.string_val.length,
                                 rhs.as.string_val.chars, rhs.as.string_val.length);
        if (out->kind == VAL_STRING) return 1;
        runtime_error(eval, line, "Failed to concatenate strings in '+='");
        return 0;
    }
    if (op == TOK_PLUS_EQ && cur.kind == VAL_LIST && rhs.kind == VAL_LIST) {
        NovaList* joined = list_concat_new(cur.as.list_val, rhs.as.list_val);
        if (joined) {
            *out = nova_val_list_take(joined);
            return 1;
        }
        runtime_error(eval, line, "Failed to concatenate lists in '+='");
        return 0;
    }
    return eval_numeric_compound(eval, op, cur, rhs, line, out);
}

/* 클래스.이름 = 값 · 클래스.이름 += 값 */
static void class_var_assign(NovaEvaluator* eval, const NovaStmt* stmt, NovaClass* cls, NovaValue rhs) {
    const char* name = stmt->as.prop_assign.name_start;
    int len = stmt->as.prop_assign.name_length;
    if (class_find_method_owner(cls, name, len, NULL)) {
        runtime_errorf(eval, stmt->line, "Cannot replace method '%.*s' of a class", len, name);
        return;
    }
    NovaValue next = nova_val_none();
    if (stmt->as.prop_assign.op == TOK_ASSIGN) {
        next = nova_clone_value(rhs);
    } else {
        const NovaValue* cur = class_find_var(cls, name, len);
        if (!cur) {
            runtime_error(eval, stmt->line, "Cannot compound-assign to undefined class variable");
            return;
        }
        if (!compound_values(eval, stmt->as.prop_assign.op, *cur, rhs, stmt->line, &next)) return;
    }
    if (!class_set_var(cls, name, len, next)) runtime_error(eval, stmt->line, "Out of memory setting class variable");
    nova_free_value(&next);
}

/* 속성 대입의 나머지 (대상 · 값은 계산됨, 가져간다) */
static NOVA_NOINLINE void prop_assign_computed(NovaEvaluator* eval, const NovaStmt* stmt,
                                               NovaValue target, NovaValue rhs) {

    if (target.kind == VAL_CLASS && target.as.class_val) {
        class_var_assign(eval, stmt, target.as.class_val, rhs);
    } else if (target.kind != VAL_INSTANCE || !target.as.instance_val) {
        runtime_error(eval, stmt->line, "Property assignment requires an instance");
    } else {
        NovaInstance* inst = target.as.instance_val;
        int idx = instance_find_prop_hinted(inst, stmt->as.prop_assign.name_start,
                                            stmt->as.prop_assign.name_length,
                                            &((NovaStmt*)stmt)->as.prop_assign.prop_hint);
        if (stmt->as.prop_assign.op == TOK_ASSIGN) {
            /* rhs 는 이 문장만 들고 있으니 복사하지 않고 그대로 넘긴다 */
            instance_set_prop_take_at(eval, inst, idx, stmt->as.prop_assign.name_start,
                                      stmt->as.prop_assign.name_length, rhs, stmt->line);
            rhs = nova_val_none();
        } else {
            /* 객체에 없고 클래스 변수면: 그 값에서 시작해 객체 속성을 만든다 (Python 과 같음) */
            const NovaValue* cv = idx < 0 ? class_find_var(inst->klass, stmt->as.prop_assign.name_start,
                                                           stmt->as.prop_assign.name_length) : NULL;
            if (idx < 0 && !cv) {
                runtime_error(eval, stmt->line, "Cannot compound-assign to undefined property");
            } else {
                NovaValue cur = cv ? *cv : inst->prop_values[idx];
                NovaValue combined = nova_val_none();
                compound_values(eval, stmt->as.prop_assign.op, cur, rhs, stmt->line, &combined);
                if (!eval->had_error) {
                    instance_set_prop(eval, inst, stmt->as.prop_assign.name_start,
                                      stmt->as.prop_assign.name_length, combined, stmt->line);
                }
                nova_free_value(&combined);
            }
        }
    }

    nova_free_value(&rhs);
    nova_free_value(&target);
}

/* 대입의 나머지 (값은 계산됨, 가져간다). 원래 실행기와 바이트코드가 같이 쓴다 */
static NOVA_NOINLINE void assign_computed(NovaEvaluator* eval, NovaEnv* env, const NovaStmt* stmt, NovaValue rhs) {

    NovaEnv* target_env = resolve_target_env_for_name(
        eval, env, stmt->as.assign.name_start, stmt->as.assign.name_length);

    if (stmt->as.assign.is_const) {
        /* const NAME = 값: 같은 곳에 이미 있으면 오류 */
        if (env_find_local(target_env, stmt->as.assign.name_start, stmt->as.assign.name_length) >= 0 &&
            env_has_const(target_env, stmt->as.assign.name_start, stmt->as.assign.name_length)) {
            is_const_name(eval, env, stmt->as.assign.name_start, stmt->as.assign.name_length, stmt->line);
        } else {
            env_set_local(target_env, stmt->as.assign.name_start, stmt->as.assign.name_length, rhs);
            env_mark_const(target_env, stmt->as.assign.name_start, stmt->as.assign.name_length);
        }
        nova_free_value(&rhs);
        return;
    }
    if (target_env && target_env->const_count > 0 &&
        is_const_name(eval, env, stmt->as.assign.name_start, stmt->as.assign.name_length, stmt->line)) {
        nova_free_value(&rhs);
        return;
    }

    int* slot_hint = (int*)&stmt->as.assign.slot_hint;
    if (stmt->as.assign.op == TOK_ASSIGN) {
        env_set_local_take(target_env, stmt->as.assign.name_start, stmt->as.assign.name_length, &rhs, slot_hint);
    } else {
        /* 빠른 길: 대상 env 에 이미 있는 변수면 그 칸에서 바로 계산한다.
           (env_get_in_eval 도 대상 env 부터 찾으므로 같은 값을 읽는다) */
        int idx = target_env ? env_find_local_hint(target_env, stmt->as.assign.name_start,
                                                   stmt->as.assign.name_length, slot_hint) : -1;
        if (idx >= 0) {
            NovaValue* slot = &target_env->values[idx];
            if (slot->kind == VAL_NUMBER && rhs.kind == VAL_NUMBER) {
                if (stmt->as.assign.op == TOK_PLUS_EQ) {
                    slot->as.number_val += rhs.as.number_val;
                } else {
                    NovaValue combined;
                    if (eval_numeric_compound(eval, stmt->as.assign.op, *slot, rhs, stmt->line, &combined)) {
                        slot->as.number_val = combined.as.number_val;
                    }
                }
                return;
            }
            if (stmt->as.assign.op == TOK_PLUS_EQ && slot->kind == VAL_STRING && rhs.kind == VAL_STRING) {
                if (!string_append_in_place(slot, rhs.as.string_val.chars, rhs.as.string_val.length, 1)) {
                    runtime_error(eval, stmt->line, "Failed to concatenate strings in '+='");
                }
                nova_free_value(&rhs);
                return;
            }
        }
        NovaValue cur;
        if (!env_get_in_eval(eval, env, stmt->as.assign.name_start, stmt->as.assign.name_length, &cur)) {
            runtime_error(eval, stmt->line, "Cannot compound-assign to undefined variable");
            nova_free_value(&rhs);
            return;
        }
        NovaValue combined = nova_val_none();
        if (stmt->as.assign.op == TOK_PLUS_EQ) {
            if (cur.kind == VAL_NUMBER && rhs.kind == VAL_NUMBER) {
                combined = nova_val_number(cur.as.number_val + rhs.as.number_val);
            } else if (cur.kind == VAL_STRING && rhs.kind == VAL_STRING) {
                combined = string_concat_val(cur.as.string_val.chars, cur.as.string_val.length,
                                             rhs.as.string_val.chars, rhs.as.string_val.length);
                if (combined.kind != VAL_STRING) {
                    runtime_error(eval, stmt->line, "Failed to concatenate strings in '+='");
                }
            } else if (cur.kind == VAL_LIST && rhs.kind == VAL_LIST) {
                NovaList* joined = list_concat_new(cur.as.list_val, rhs.as.list_val);
                if (!joined) {
                    runtime_error(eval, stmt->line, "Failed to concatenate lists in '+='");
                } else {
                    combined = nova_val_list_take(joined);
                }
            } else {
                runtime_error(eval, stmt->line, "Unsupported compound assignment types for '+='");
            }
        } else {
            eval_numeric_compound(eval, stmt->as.assign.op, cur, rhs, stmt->line, &combined);
        }

        if (!eval->had_error) {
            env_set_local_take(target_env, stmt->as.assign.name_start, stmt->as.assign.name_length,
                               &combined, slot_hint);
        }
        nova_free_value(&cur);
        nova_free_value(&combined);
    }

    nova_free_value(&rhs);
    return;
}

static NOVA_NOINLINE NovaExecResult exec_assign(NovaEvaluator* eval, NovaEnv* env, const NovaStmt* stmt) {
    NovaValue rhs = eval_expr(eval, env, stmt->as.assign.value);
    if (eval->had_error) {
        nova_free_value(&rhs);
        return exec_normal(nova_val_none());
    }
    assign_computed(eval, env, stmt, rhs);
    return exec_normal(nova_val_none());
}

/* 재귀 경로에 자주 오는 문장(블록 · if · return · 식 · while)만 여기서 처리해서 C 스택 프레임을 작게 유지한다.
   나머지는 큰 exec_stmt_slow 로 (그 함수는 지역 변수가 많아 프레임이 1KB 넘음) */
/* if / elif / else: elif 는 else 자리에 든 if 라서 그대로 재귀하면 elif 가 많을 때
   C 스택을 elif 수만큼 쓴다 (최적화 없는 MSVC 빌드는 1000 개 근처에서 넘침). 그래서 elif 는 반복으로 따라간다.
   elif 하나는 예전처럼 문장 하나로 세고 줄 번호도 옮긴다 */
static NovaExecResult exec_if_chain(NovaEvaluator* eval, NovaEnv* env, const NovaStmt* stmt) {
    for (;;) {
        NovaValue cond = eval_expr(eval, env, stmt->as.if_stmt.condition);
        int branch_true = is_truthy(cond);
        nova_free_value(&cond);
        if (eval->had_error) return exec_normal(nova_val_none());
        if (branch_true) {
            return exec_stmt(eval, env, stmt->as.if_stmt.then_branch);
        }
        const NovaStmt* next = stmt->as.if_stmt.else_branch;
        if (!next) return exec_normal(nova_val_none());
        if (next->kind != STMT_IF) return exec_stmt(eval, env, next);
        eval->current_line = next->line;
        if (eval->max_steps > 0 && ++eval->steps > eval->max_steps) {
            if (!eval->aborted) {
                eval->aborted = 1;
                runtime_error(eval, next->line, "Step limit exceeded (possible infinite loop)");
            }
            eval->had_error = 1;
            return exec_normal(nova_val_none());
        }
        stmt = next;
    }
}

static NovaExecResult exec_stmt(NovaEvaluator* eval, NovaEnv* env, const NovaStmt* stmt) {
    if (!stmt || eval->had_error) {
        return exec_normal(nova_val_none());
    }
    eval->current_line = stmt->line;
    /* 무한 루프 방지: 반복문 몸체도 여기를 지나므로 문장 수로 센다 */
    if (eval->max_steps > 0 && ++eval->steps > eval->max_steps) {
        if (!eval->aborted) {
            eval->aborted = 1;
            runtime_error(eval, stmt->line, "Step limit exceeded (possible infinite loop)");
        }
        eval->had_error = 1;
        return exec_normal(nova_val_none());
    }
    switch (stmt->kind) {
        case STMT_PASS:
            return exec_normal(nova_val_none());
        case STMT_EXPR: {
            NovaValue v = eval_expr(eval, env, stmt->as.expr);
            nova_free_value(&v);
            return exec_normal(nova_val_none());
        }
        case STMT_RETURN: {
            NovaValue ret = stmt->as.return_value
                                ? eval_expr(eval, env, stmt->as.return_value)
                                : nova_val_none();
            return exec_return(ret);
        }
        case STMT_IF:
            return exec_if_chain(eval, env, stmt);
        case STMT_BLOCK: {
            for (int i = 0; i < stmt->as.block.count; i++) {
                if (eval->had_error) break;
                NovaExecResult r = exec_stmt(eval, env, stmt->as.block.items[i]);
                if (r.flow != FLOW_NORMAL) {
                    return r;
                }
                nova_free_value(&r.value);
            }
            return exec_normal(nova_val_none());
        }
        case STMT_ASSIGN:
            return exec_assign(eval, env, stmt);
        case STMT_TRY_CATCH:
            return exec_try(eval, env, stmt);
        default:
            return exec_stmt_slow(eval, env, stmt);
    }
}

/* 클래스 변수 계산: 위에서부터, 앞의 클래스 변수 이름도 쓸 수 있다 */
static NOVA_NOINLINE void class_init_vars(NovaEvaluator* eval, NovaEnv* env, const NovaStmt* stmt, NovaClass* cls) {
    NovaEnv* scope = nova_env_new(env);
    if (!scope) {
        runtime_error(eval, stmt->line, "Out of memory defining class");
        return;
    }
    for (int i = 0; i < stmt->as.class_def.var_count && !eval->had_error; i++) {
        const NovaStmt* a = stmt->as.class_def.vars[i];
        const char* name = a->as.assign.name_start;
        int len = a->as.assign.name_length;
        if (class_find_method_owner(cls, name, len, NULL)) {
            runtime_errorf(eval, a->line, "Class variable '%.*s' has the same name as a method", len, name);
            break;
        }
        NovaValue v = eval_expr(eval, scope, a->as.assign.value);
        if (!eval->had_error) {
            env_set_local(scope, name, len, v);
            if (!class_set_var(cls, name, len, v)) runtime_error(eval, a->line, "Out of memory defining class");
        }
        nova_free_value(&v);
    }
    nova_env_release(scope);
}

static char* dup_or_null(const char* s) {
    return s ? nova_dup_n(s, (int)strlen(s)) : NULL;
}

/* try (catch) finally: finally 는 언제나 돈다 (Python 과 같음).
   - try · catch 의 결과 (return 값 · break · continue · 안 잡힌 오류) 는 finally 가 끝난 뒤 그대로 이어진다
   - finally 안에서 return · break · continue 하거나 오류가 나면 그것이 앞의 결과를 대신한다
   - 단계 한도로 멈췄으면 finally 도 돌지 않는다 (잡을 수 없는 멈춤)
   catch 가 없으면 try 안의 오류는 잡히지 않은 오류라 원래처럼 바로 화면에 찍힌다 */
static NOVA_NOINLINE NovaExecResult exec_try_finally(NovaEvaluator* eval, NovaEnv* env, const NovaStmt* stmt) {
    NovaExecResult res;
    if (stmt->as.try_catch.catch_block) {
        /* try / catch 부분은 원래 처리 그대로 (finally 없는 문장처럼) */
        NovaStmt plain = *stmt;
        plain.as.try_catch.finally_block = NULL;
        res = exec_try(eval, env, &plain);
    } else {
        /* catch 가 없어도 오류는 finally 가 끝난 뒤에 나가므로 그때 찍는다 (finally 가 return 하면 안 찍힘) */
        eval->try_depth++;
        res = exec_stmt(eval, env, stmt->as.try_catch.try_block);
        eval->try_depth--;
    }
    if (eval->aborted) {
        nova_free_value(&res.value);
        eval->had_error = 1;
        return exec_normal(nova_val_none());
    }

    int pending_error = eval->had_error;
    int pending_line = eval->current_line;
    int print_pending = pending_error && !stmt->as.try_catch.catch_block;
    char* saved_msg = NULL;
    char* saved_type = NULL;
    int saved_code = 0;
    if (pending_error) {
        saved_msg = dup_or_null(eval->last_error_msg);
        saved_type = dup_or_null(eval->last_error_type);
        saved_code = eval->last_error_code;
        nova_free_value(&res.value);
        res = exec_normal(nova_val_none());
    }
    eval->had_error = 0;
    eval->caught_error = 0;

    NovaExecResult fin = exec_stmt(eval, env, stmt->as.try_catch.finally_block);
    if (eval->had_error || fin.flow != FLOW_NORMAL) {
        /* finally 의 오류 · return · break 가 앞의 결과를 대신한다 */
        nova_free_value(&res.value);
        free(saved_msg);
        free(saved_type);
        return fin;
    }
    nova_free_value(&fin.value);

    if (pending_error) {
        set_last_error_msg(eval, saved_msg ? saved_msg : "Runtime error");
        set_last_error_type(eval, saved_type ? saved_type : "RuntimeError");
        eval->last_error_code = saved_code;
        free(saved_msg);
        free(saved_type);
        eval->had_error = 1;
        eval->caught_error = 1;
        if (print_pending && eval->try_depth <= 0) {
            fprintf(stderr, "[line %d] Runtime error: %s\n", pending_line, eval->last_error_msg);
        }
        return exec_normal(nova_val_none());
    }
    return res;
}

/* try: 재귀 안에서 자주 겹치므로 큰 exec_stmt_slow 를 거치지 않게 따로 둔다 */
static NOVA_NOINLINE NovaExecResult exec_try(NovaEvaluator* eval, NovaEnv* env, const NovaStmt* stmt) {
    if (stmt->as.try_catch.finally_block || !stmt->as.try_catch.catch_block) {
        return exec_try_finally(eval, env, stmt);
    }
    int prev_err = eval->had_error;
    eval->had_error = 0;
    eval->caught_error = 0;

    eval->try_depth++;
    NovaExecResult try_res = exec_stmt(eval, env, stmt->as.try_catch.try_block);
    eval->try_depth--;
    if (eval->aborted) {
        /* 단계 한도는 try 로 못 잡는다 (잡히면 루프가 계속 돌 수 있어서) */
        nova_free_value(&try_res.value);
        eval->had_error = 1;
        return exec_normal(nova_val_none());
    }
    if (eval->had_error || eval->caught_error) {
        nova_free_value(&try_res.value);
        const char* err_msg = eval->last_error_msg ? eval->last_error_msg : "Runtime error";
        eval->had_error = 0;
        eval->caught_error = 0;

        if (stmt->as.try_catch.err_var_start && stmt->as.try_catch.err_var_length > 0) {
            NovaValue err_val = nova_val_string_n(err_msg, (int)strlen(err_msg));
            env_set_local(env, stmt->as.try_catch.err_var_start,
                          stmt->as.try_catch.err_var_length, err_val);
            nova_free_value(&err_val);
        }

        if (stmt->as.try_catch.catch_block) {
            return exec_stmt(eval, env, stmt->as.try_catch.catch_block);
        }
        if (prev_err) {
            eval->had_error = 1;
        }
        return exec_normal(nova_val_none());
    }

    if (prev_err) {
        eval->had_error = 1;
    }
    return try_res;
}

static NOVA_NOINLINE NovaExecResult exec_stmt_slow(NovaEvaluator* eval, NovaEnv* env, const NovaStmt* stmt) {
    if (!stmt || eval->had_error) {
        return exec_normal(nova_val_none());
    }

    switch (stmt->kind) {
        case STMT_PASS:
            return exec_normal(nova_val_none());

        case STMT_BREAK:
            return exec_flow(FLOW_BREAK, nova_val_none());

        case STMT_CONTINUE:
            return exec_flow(FLOW_CONTINUE, nova_val_none());

        case STMT_DEL: {
            const NovaExpr* ie = stmt->as.expr;
            NovaValue target = eval_expr(eval, env, ie->as.index.target);
            if (eval->had_error) {
                nova_free_value(&target);
                return exec_normal(nova_val_none());
            }
            NovaValue idx = eval_expr(eval, env, ie->as.index.index);
            if (eval->had_error) {
                nova_free_value(&idx);
                nova_free_value(&target);
                return exec_normal(nova_val_none());
            }
            if (target.kind == VAL_DICT && target.as.dict_val) {
                if (cow_prepare_target(eval, env, ie->as.index.target, &target, stmt->line) &&
                    !nova_dict_remove(target.as.dict_val, idx, NULL)) {
                    NovaStrBuf kb;
                    nova_sb_init(&kb);
                    nova_sb_append_cstr(&kb, "Key not found in dict: ");
                    value_append(&kb, idx, 1, 0);
                    char* msg = nova_sb_take(&kb, NULL);
                    runtime_error(eval, stmt->line, msg ? msg : "Key not found in dict");
                    free(msg);
                }
            } else if (target.kind == VAL_LIST && target.as.list_val && target.as.list_val->ref_count > 0) {
                long at = 0;
                if (idx.kind != VAL_NUMBER) {
                    runtime_error(eval, stmt->line, "List index must be a number");
                } else if (!resolve_index(target.as.list_val->count, idx.as.number_val, &at)) {
                    runtime_error(eval, stmt->line, "List index out of range");
                } else if (cow_prepare_target(eval, env, ie->as.index.target, &target, stmt->line)) {
                    NovaList* l = target.as.list_val;
                    nova_free_value(&l->items[at]);
                    memmove(&l->items[at], &l->items[at + 1], sizeof(NovaValue) * (size_t)(l->count - at - 1));
                    l->count--;
                }
            } else {
                runtime_error(eval, stmt->line, "del needs a list or dict item");
            }
            nova_free_value(&idx);
            nova_free_value(&target);
            return exec_normal(nova_val_none());
        }

        case STMT_GLOBAL: {
            for (int i = 0; i < stmt->as.global_stmt.count; i++) {
                if (eval->had_error) break;
                if (stmt->as.global_stmt.is_nonlocal) {
                    env_declare_nonlocal(eval, env, stmt->as.global_stmt.names[i],
                                         stmt->as.global_stmt.name_lengths[i], stmt->line);
                    continue;
                }
                env_declare_global(eval, env,
                                   stmt->as.global_stmt.names[i],
                                   stmt->as.global_stmt.name_lengths[i],
                                   stmt->line);
            }
            return exec_normal(nova_val_none());
        }

        case STMT_EXPR: {
            NovaValue v = eval_expr(eval, env, stmt->as.expr);
            nova_free_value(&v);
            return exec_normal(nova_val_none());
        }

        case STMT_ENUM: {
            /* enum 은 이름 → 숫자 dict 를 const 로 (Tyre.SOFT · keys(Tyre) · for name in Tyre) */
            NovaDict* d = nova_dict_new();
            double next = 0;
            for (int i = 0; d && i < stmt->as.enum_def.count && !eval->had_error; i++) {
                NovaValue v = nova_val_number(next);
                if (stmt->as.enum_def.values[i]) {
                    nova_free_value(&v);
                    v = eval_expr(eval, env, stmt->as.enum_def.values[i]);
                    if (eval->had_error) {
                        nova_free_value(&v);
                        break;
                    }
                }
                if (v.kind == VAL_NUMBER) next = v.as.number_val + 1;
                NovaValue k = nova_val_string_n(stmt->as.enum_def.members[i], stmt->as.enum_def.member_lens[i]);
                nova_dict_set(d, k, v);
                nova_free_value(&k);
                nova_free_value(&v);
            }
            if (!d) runtime_error(eval, stmt->line, "Out of memory in enum");
            if (d && !eval->had_error) {
                const char* nm = stmt->as.enum_def.name;
                int nl = stmt->as.enum_def.name_len;
                NovaEnv* target_env = resolve_target_env_for_name(eval, env, nm, nl);
                if (!is_const_name(eval, env, nm, nl, stmt->line)) {
                    NovaValue dv = nova_val_dict_take(d);
                    env_set_local(target_env, nm, nl, dv);
                    env_mark_const(target_env, nm, nl);
                    nova_free_value(&dv);
                    d = NULL;
                }
            }
            if (d) nova_dict_release(d);
            return exec_normal(nova_val_none());
        }

        case STMT_IMPORT:
            nova_exec_import(eval, stmt->as.import_stmt.path, stmt->line);
            return exec_normal(nova_val_none());

        case STMT_THROW:
        case STMT_ASSERT: {
            NovaValue v = eval_expr(eval, env, stmt->as.throw_stmt.value);
            if (eval->had_error) {
                nova_free_value(&v);
                return exec_normal(nova_val_none());
            }
            if (stmt->kind == STMT_ASSERT && is_truthy(v)) {
                nova_free_value(&v);
                return exec_normal(nova_val_none());
            }
            NovaValue mv = nova_val_none();
            if (stmt->kind == STMT_ASSERT && stmt->as.throw_stmt.message) {
                mv = eval_expr(eval, env, stmt->as.throw_stmt.message);
                if (eval->had_error) {
                    nova_free_value(&mv);
                    nova_free_value(&v);
                    return exec_normal(nova_val_none());
                }
            }
            NovaStrBuf sb;
            nova_sb_init(&sb);
            if (stmt->kind == STMT_ASSERT) {
                nova_sb_append_cstr(&sb, "Assertion failed");
                if (mv.kind != VAL_NONE) {
                    nova_sb_append_cstr(&sb, ": ");
                    value_append(&sb, mv, 0, 0);
                }
            } else {
                value_append(&sb, v, 0, 0); /* throw 값 → 오류 메시지 (catch e 의 e) */
            }
            char* msg = nova_sb_take(&sb, NULL);
            runtime_error_typed(eval, stmt->line,
                                stmt->kind == STMT_ASSERT ? "AssertionError" : "ThrownError",
                                stmt->kind == STMT_ASSERT ? 3 : 2,
                                msg ? msg : "Error");
            free(msg);
            nova_free_value(&mv);
            nova_free_value(&v);
            return exec_normal(nova_val_none());
        }

        case STMT_MATCH: {
            NovaValue subj = eval_expr(eval, env, stmt->as.match_stmt.subject);
            NovaExecResult res = exec_normal(nova_val_none());
            for (int i = 0; !eval->had_error && i < stmt->as.match_stmt.case_count; i++) {
                int hit = stmt->as.match_stmt.pattern_counts[i] == 0; /* case _ */
                for (int k = 0; !hit && !eval->had_error && k < stmt->as.match_stmt.pattern_counts[i]; k++) {
                    NovaValue pv = eval_expr(eval, env, stmt->as.match_stmt.patterns[i][k]);
                    hit = !eval->had_error && values_equal(subj, pv);
                    nova_free_value(&pv);
                }
                if (hit && !eval->had_error && stmt->as.match_stmt.guards[i]) {
                    NovaValue gv = eval_expr(eval, env, stmt->as.match_stmt.guards[i]);
                    hit = !eval->had_error && is_truthy(gv);
                    nova_free_value(&gv);
                }
                if (hit) {
                    res = exec_stmt(eval, env, stmt->as.match_stmt.bodies[i]);
                    break;
                }
            }
            nova_free_value(&subj);
            return res;
        }

        case STMT_MULTI_ASSIGN: {
            /* 오른쪽을 다 계산한 뒤에 넣는다 → a, b = b, a 가 된다 */
            NovaValue rhs = eval_expr(eval, env, stmt->as.multi_assign.value);
            int n = stmt->as.multi_assign.count;
            if (!eval->had_error) {
                if (rhs.kind != VAL_LIST || !rhs.as.list_val || rhs.as.list_val->count != n) {
                    char msg[96];
                    snprintf(msg, sizeof msg, "Cannot unpack: expected %d values", n);
                    runtime_error(eval, stmt->line, msg);
                } else {
                    for (int k = 0; k < n; k++) {
                        const char* vn = stmt->as.multi_assign.names[k];
                        int vl = stmt->as.multi_assign.lens[k];
                        if (is_const_name(eval, env, vn, vl, stmt->line)) break;
                        env_set_local(resolve_target_env_for_name(eval, env, vn, vl), vn, vl, rhs.as.list_val->items[k]);
                    }
                }
            }
            nova_free_value(&rhs);
            return exec_normal(nova_val_none());
        }

        case STMT_ASSIGN:
            return exec_assign(eval, env, stmt);

        case STMT_INDEX_ASSIGN: {
            NovaValue target = eval_expr(eval, env, stmt->as.index_assign.target);
            if (eval->had_error) {
                nova_free_value(&target);
                return exec_normal(nova_val_none());
            }

            NovaValue idx_val = eval_expr(eval, env, stmt->as.index_assign.index);
            if (eval->had_error) {
                nova_free_value(&idx_val);
                nova_free_value(&target);
                return exec_normal(nova_val_none());
            }

            NovaValue rhs = eval_expr(eval, env, stmt->as.index_assign.value);
            if (eval->had_error) {
                nova_free_value(&rhs);
                nova_free_value(&idx_val);
                nova_free_value(&target);
                return exec_normal(nova_val_none());
            }
            index_assign_computed(eval, env, stmt, target, idx_val, rhs);
            return exec_normal(nova_val_none());
        }

        case STMT_PROP_ASSIGN: {
            NovaValue target = eval_expr(eval, env, stmt->as.prop_assign.target);
            if (eval->had_error) {
                nova_free_value(&target);
                return exec_normal(nova_val_none());
            }
            NovaValue rhs = eval_expr(eval, env, stmt->as.prop_assign.value);
            if (eval->had_error) {
                nova_free_value(&rhs);
                nova_free_value(&target);
                return exec_normal(nova_val_none());
            }
            prop_assign_computed(eval, stmt, target, rhs);
            return exec_normal(nova_val_none());
        }

        case STMT_RETURN: {
            NovaValue ret = stmt->as.return_value
                                ? eval_expr(eval, env, stmt->as.return_value)
                                : nova_val_none();
            return exec_return(ret);
        }

        case STMT_IF:
            return exec_if_chain(eval, env, stmt);

        case STMT_WHILE: {
            {
                NovaExecResult vr;
                if (vm_try_loop(eval, env, stmt, &vr)) return vr;
            }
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
                if (step.flow == FLOW_BREAK) {
                    nova_free_value(&step.value);
                    break;
                }
                if (step.flow == FLOW_CONTINUE) {
                    nova_free_value(&step.value);
                    continue;
                }
                nova_free_value(&step.value);
            }
            return exec_normal(nova_val_none());
        }

        case STMT_FOR: {
            {
                NovaExecResult vr;
                if (vm_try_loop(eval, env, stmt, &vr)) return vr;
            }
            /* for i in range(...): 리스트를 만들지 않고 숫자만 세며 돈다 (큰 range 도 메모리 안 씀) */
            const NovaExpr* it = stmt->as.for_stmt.iterable;
            if (it && it->kind == EXPR_CALL && it->as.call.callee &&
                it->as.call.callee->kind == EXPR_VAR &&
                it->as.call.callee->as.ident.length == 5 &&
                strncmp(it->as.call.callee->as.ident.start, "range", 5) == 0 &&
                it->as.call.arg_count >= 1 && it->as.call.arg_count <= 3 &&
                !call_has_named_args(it) && stmt->as.for_stmt.more_count == 0) {
                return exec_for_lazy_range(eval, env, stmt, it);
            }
            NovaValue iter_val = eval_expr(eval, env, stmt->as.for_stmt.iterable);
            if (eval->had_error) {
                nova_free_value(&iter_val);
                return exec_normal(nova_val_none());
            }

            /* for k in dict: 키를 넣은 순서대로 (돌기 전에 키 목록을 떠 둔다 → 도는 중에 dict 를 바꿔도 안전) */
            if (iter_val.kind == VAL_DICT && iter_val.as.dict_val) {
                NovaDict* d = iter_val.as.dict_val;
                NovaList* ks = nova_list_new(d->count > 0 ? d->count : 1);
                for (int i = 0; ks && i < d->count; i++) nova_list_append(ks, d->keys[i]);
                nova_free_value(&iter_val);
                if (!ks) {
                    runtime_error(eval, stmt->line, "Out of memory iterating dict");
                    return exec_normal(nova_val_none());
                }
                iter_val = nova_val_list_take(ks);
            }

            NovaExecResult final_res = exec_normal(nova_val_none());
            NovaEnv* loop_var_env = resolve_target_env_for_name(
                eval, env, stmt->as.for_stmt.var_start, stmt->as.for_stmt.var_length);

            if (iter_val.kind == VAL_LIST) {
                NovaList* list = iter_val.as.list_val;
                if (!list || list->ref_count <= 0) {
                    runtime_error(eval, stmt->line, "Invalid list in for loop");
                } else {
                    for (int i = 0; i < list->count; i++) {
                        if (eval->had_error) break;
                        NovaValue elem = nova_clone_value(list->items[i]);
                        if (stmt->as.for_stmt.more_count > 0) {
                            /* for a, b in [[1, 2], ...] */
                            int want = stmt->as.for_stmt.more_count + 1;
                            if (elem.kind != VAL_LIST || !elem.as.list_val || elem.as.list_val->count != want) {
                                char msg[96];
                                snprintf(msg, sizeof msg, "for loop expected items with %d values to unpack", want);
                                runtime_error(eval, stmt->line, msg);
                                nova_free_value(&elem);
                                break;
                            }
                            for (int k = 0; k < want; k++) {
                                const char* vn = k == 0 ? stmt->as.for_stmt.var_start : stmt->as.for_stmt.more_vars[k - 1];
                                int vl = k == 0 ? stmt->as.for_stmt.var_length : stmt->as.for_stmt.more_lens[k - 1];
                                env_set_local(resolve_target_env_for_name(eval, env, vn, vl), vn, vl, elem.as.list_val->items[k]);
                            }
                        } else {
                            env_set_local(loop_var_env, stmt->as.for_stmt.var_start,
                                          stmt->as.for_stmt.var_length, elem);
                        }
                        nova_free_value(&elem);

                        NovaExecResult step = exec_stmt(eval, env, stmt->as.for_stmt.body);
                        if (step.flow == FLOW_RETURN) {
                            final_res = step;
                            break;
                        }
                        if (step.flow == FLOW_BREAK) {
                            nova_free_value(&step.value);
                            break;
                        }
                        if (step.flow == FLOW_CONTINUE) {
                            nova_free_value(&step.value);
                            continue;
                        }
                        nova_free_value(&step.value);
                    }
                }
            } else if (iter_val.kind == VAL_STRING) {
                const char* chars = iter_val.as.string_val.chars;
                int len = iter_val.as.string_val.length;
                for (int i = 0, cl = 1; i < len; i += cl) {
                    if (eval->had_error) break;
                    cl = nova_utf8_char_len(chars, len, i); /* 글자 단위 */
                    NovaValue ch = nova_val_string_n(chars ? (chars + i) : "", cl);
                    env_set_local(loop_var_env, stmt->as.for_stmt.var_start,
                                  stmt->as.for_stmt.var_length, ch);
                    nova_free_value(&ch);

                    NovaExecResult step = exec_stmt(eval, env, stmt->as.for_stmt.body);
                    if (step.flow == FLOW_RETURN) {
                        final_res = step;
                        break;
                    }
                    if (step.flow == FLOW_BREAK) {
                        nova_free_value(&step.value);
                        break;
                    }
                    if (step.flow == FLOW_CONTINUE) {
                        nova_free_value(&step.value);
                        continue;
                    }
                    nova_free_value(&step.value);
                }
            } else {
                runtime_error(eval, stmt->line, "for loop requires a list, dict or string");
            }

            nova_free_value(&iter_val);
            return final_res;
        }

        case STMT_FOR_RANGE: {
            NovaValue start_v = eval_expr(eval, env, stmt->as.for_range.start_expr);
            if (eval->had_error) {
                nova_free_value(&start_v);
                return exec_normal(nova_val_none());
            }
            NovaValue end_v = eval_expr(eval, env, stmt->as.for_range.end_expr);
            if (eval->had_error) {
                nova_free_value(&end_v);
                nova_free_value(&start_v);
                return exec_normal(nova_val_none());
            }

            if (start_v.kind != VAL_NUMBER || end_v.kind != VAL_NUMBER ||
                !isfinite(start_v.as.number_val) || !isfinite(end_v.as.number_val)) {
                nova_free_value(&end_v);
                nova_free_value(&start_v);
                runtime_error(eval, stmt->line, "Range loop bounds must be finite numbers");
                return exec_normal(nova_val_none());
            }

            long start = dbl_to_long_sat(trunc(start_v.as.number_val));
            long end = dbl_to_long_sat(trunc(end_v.as.number_val));
            int inclusive = stmt->as.for_range.inclusive;
            nova_free_value(&end_v);
            nova_free_value(&start_v);

            NovaExecResult final_res = exec_normal(nova_val_none());
            NovaEnv* loop_var_env = resolve_target_env_for_name(
                eval, env, stmt->as.for_range.var_start, stmt->as.for_range.var_length);

            if (start <= end) {
                for (long cur = start;; cur++) {
                    if (eval->had_error) break;
                    if (inclusive ? (cur > end) : (cur >= end)) break;

                    env_set_number_hint(loop_var_env, stmt->as.for_range.var_start,
                                        stmt->as.for_range.var_length,
                                        (int*)&stmt->as.for_range.slot_hint, (double)cur);

                    NovaExecResult step = exec_stmt(eval, env, stmt->as.for_range.body);
                    if (step.flow == FLOW_RETURN) {
                        final_res = step;
                        break;
                    }
                    if (step.flow == FLOW_BREAK) {
                        nova_free_value(&step.value);
                        break;
                    }
                    if (step.flow == FLOW_CONTINUE) {
                        nova_free_value(&step.value);
                    } else {
                        nova_free_value(&step.value);
                    }
                    if (cur == LONG_MAX) break;
                }
            } else {
                for (long cur = start;; cur--) {
                    if (eval->had_error) break;
                    if (inclusive ? (cur < end) : (cur <= end)) break;

                    env_set_number_hint(loop_var_env, stmt->as.for_range.var_start,
                                        stmt->as.for_range.var_length,
                                        (int*)&stmt->as.for_range.slot_hint, (double)cur);

                    NovaExecResult step = exec_stmt(eval, env, stmt->as.for_range.body);
                    if (step.flow == FLOW_RETURN) {
                        final_res = step;
                        break;
                    }
                    if (step.flow == FLOW_BREAK) {
                        nova_free_value(&step.value);
                        break;
                    }
                    if (step.flow == FLOW_CONTINUE) {
                        nova_free_value(&step.value);
                    } else {
                        nova_free_value(&step.value);
                    }
                    if (cur == LONG_MIN) break;
                }
            }

            return final_res;
        }

        case STMT_FUNC_DEF: {
            NovaValue fn = nova_val_func(stmt, env);
            env_set_local(env, stmt->as.func_def.name_start, stmt->as.func_def.name_length, fn);
            nova_free_value(&fn);
            return exec_normal(nova_val_none());
        }

        case STMT_CLASS_DEF: {
            NovaClass* base = NULL;
            if (stmt->as.class_def.base) {
                NovaValue bv = eval_expr(eval, env, stmt->as.class_def.base);
                if (!eval->had_error && (bv.kind != VAL_CLASS || !bv.as.class_val)) {
                    runtime_error(eval, stmt->line, "Base class must be a class");
                }
                if (eval->had_error) {
                    nova_free_value(&bv);
                    return exec_normal(nova_val_none());
                }
                base = bv.as.class_val;
                base->ref_count++;
                nova_free_value(&bv);
            }
            NovaValue cls_val = make_class_value(stmt, env);
            if (cls_val.kind == VAL_CLASS) cls_val.as.class_val->base = base;
            else if (base) nova_free_value(&(NovaValue){.kind = VAL_CLASS, .as.class_val = base});
            if (stmt->as.class_def.var_count > 0 && cls_val.kind == VAL_CLASS) {
                class_init_vars(eval, env, stmt, cls_val.as.class_val);
                if (eval->had_error) {
                    nova_free_value(&cls_val);
                    return exec_normal(nova_val_none());
                }
            }
            env_set_local(env, stmt->as.class_def.name_start, stmt->as.class_def.name_length, cls_val);
            nova_free_value(&cls_val);
            return exec_normal(nova_val_none());
        }

        case STMT_TRY_CATCH:
            return exec_try(eval, env, stmt);

        case STMT_BLOCK: {
            for (int i = 0; i < stmt->as.block.count; i++) {
                if (eval->had_error) break;
                NovaExecResult r = exec_stmt(eval, env, stmt->as.block.items[i]);
                if (r.flow != FLOW_NORMAL) {
                    return r;
                }
                nova_free_value(&r.value);
            }
            return exec_normal(nova_val_none());
        }
    }

    return exec_normal(nova_val_none());
}

void nova_evaluator_init(NovaEvaluator* eval) {
    if (!eval) return;
    eval->globals = nova_env_new(NULL);
    if (eval->globals) {
        eval->globals->is_evaluator_root = 1;
        nova_heap_attach_root(nova_heap_new(), eval->globals);
    }
    eval->user_data = NULL;
    eval->had_error = 0;
    eval->caught_error = 0;
    eval->last_error_msg = NULL;
    eval->last_error_type = NULL;
    eval->last_error_code = 0;
    eval->try_depth = 0;
    eval->call_depth = 0;
    eval->stack_base = NULL;
    eval->max_steps = 0;
    eval->steps = 0;
    eval->aborted = 0;
    eval->current_line = 0;
    eval->rng_state = 0x9E3779B97F4A7C15ULL;
    eval->import_dir = NULL;
    eval->modules = NULL;
    eval->env_cache = NULL;
    nova_stdlib_register(eval);
}

void nova_evaluator_free(NovaEvaluator* eval) {
    if (!eval) return;
    env_cache_free(eval);
    if (eval->globals) {
        /* 클래스 변수가 그 클래스의 객체를 들고 있으면 (싱글턴) 순환이라 먼저 비운다 */
        for (int i = 0; i < eval->globals->count; i++) {
            NovaValue* v = &eval->globals->values[i];
            if (v->kind == VAL_CLASS && v->as.class_val && v->as.class_val->vars) {
                NovaDict* vars = v->as.class_val->vars;
                v->as.class_val->vars = NULL;
                nova_dict_release(vars);
            }
        }
        NovaHeap* heap = eval->globals->heap;
        nova_env_clear_entries(eval->globals);
        nova_env_release(eval->globals);
        eval->globals = NULL;
        nova_heap_free(heap); /* 스크립트가 남긴 순환까지 푼다 (스크립트를 다시 읽을 때마다 새지 않게) */
    }
    free(eval->last_error_msg);
    eval->last_error_msg = NULL;
    free(eval->last_error_type);
    eval->last_error_type = NULL;
    eval->last_error_code = 0;
    eval->caught_error = 0;
    free((void*)eval->import_dir);
    eval->import_dir = NULL;
    if (eval->modules) {
        NovaModules* m = (NovaModules*)eval->modules;
        for (int i = 0; i < m->count; i++) free(m->paths[i]);
        free(m->paths);
        free(m);
        eval->modules = NULL;
    }
    eval->user_data = NULL;
}

NovaValue nova_eval_program(NovaEvaluator* eval, const NovaProgram* program) {
    NovaValue last = nova_val_none();
    if (!eval || !program) return last;
    for (int i = 0; i < program->count; i++) {
        if (eval->had_error) break;
        NovaExecResult r = exec_stmt(eval, eval->globals, program->statements[i]);
        nova_free_value(&last);
        if (r.flow == FLOW_BREAK || r.flow == FLOW_CONTINUE) {
            nova_free_value(&r.value);
            runtime_error(eval, program->statements[i]->line,
                          "Loop control statement used outside of a loop");
            last = nova_val_none();
            break;
        }
        last = r.value;
        if (r.flow == FLOW_RETURN) {
            break;
        }
    }
    return last;
}
int nova_values_equal(NovaValue a, NovaValue b) {
    return values_equal(a, b);
}

static int env_has_const(const NovaEnv* env, const char* name, int len) {
    for (int i = 0; env && i < env->const_count; i++) {
        if ((int)strlen(env->consts[i]) == len && strncmp(env->consts[i], name, (size_t)len) == 0) return 1;
    }
    return 0;
}

/* name 에 값을 넣으려는데 const 면 오류를 내고 1 */
static int is_const_name(NovaEvaluator* eval, NovaEnv* env, const char* name, int len, int line) {
    NovaEnv* w = resolve_target_env_for_name(eval, env, name, len);
    if (!w || w->const_count == 0) return 0; /* 빠른 길: const 가 없는 범위 */
    if (env_find_local(w, name, len) >= 0 && env_has_const(w, name, len)) {
        char msg[160];
        snprintf(msg, sizeof msg, "Cannot change constant '%.*s'", len, name);
        runtime_error(eval, line, msg);
        return 1;
    }
    return 0;
}

static void env_mark_const(NovaEnv* env, const char* name, int len) {
    if (!env || env_has_const(env, name, len)) return;
    char** c = (char**)realloc(env->consts, sizeof(char*) * (size_t)(env->const_count + 1));
    if (!c) return;
    env->consts = c;
    env->consts[env->const_count] = nova_dup_n(name, len);
    if (env->consts[env->const_count]) env->const_count++;
}

/* ---- import "파일.nova" ---- */
/* 호스트가 정한 폴더(nova_host_set_import_dir) 안의 파일만. 절대 경로 · .. 는 막는다 (모드 스크립트가 아무 파일이나 못 읽게) */
static NOVA_NOINLINE void nova_exec_import(NovaEvaluator* eval, const char* path, int line) {
    if (!eval->import_dir) {
        runtime_error(eval, line, "import is disabled (the host has not set an import folder)");
        return;
    }
    size_t plen = path ? strlen(path) : 0;
    int bad = plen == 0 || plen > 200 || path[0] == '/' || path[0] == '\\' ||
              (plen > 1 && path[1] == ':') || strstr(path, "..") != NULL;
    if (bad) {
        runtime_error(eval, line, "import path must be a relative file inside the import folder (no '..')");
        return;
    }
    NovaModules* mods = (NovaModules*)eval->modules;
    if (!mods) {
        mods = (NovaModules*)calloc(1, sizeof(NovaModules));
        if (!mods) {
            runtime_error(eval, line, "Out of memory");
            return;
        }
        eval->modules = mods;
    }
    for (int i = 0; i < mods->count; i++) {
        if (strcmp(mods->paths[i], path) == 0) return; /* 이미 불러옴 */
    }
    size_t dlen = strlen(eval->import_dir);
    char* full = (char*)malloc(dlen + plen + 2);
    if (!full) {
        runtime_error(eval, line, "Out of memory");
        return;
    }
    memcpy(full, eval->import_dir, dlen);
    full[dlen] = '/';
    memcpy(full + dlen + 1, path, plen + 1);
    FILE* fp = fopen(full, "rb");
    free(full);
    if (!fp) {
        char msg[256];
        snprintf(msg, sizeof msg, "Cannot import '%s' (file not found)", path);
        runtime_error(eval, line, msg);
        return;
    }
    NovaStrBuf sb;
    nova_sb_init(&sb);
    char chunk[4096];
    size_t got;
    while ((got = fread(chunk, 1, sizeof chunk, fp)) > 0) {
        nova_sb_append(&sb, chunk, (int)got);
        if (sb.len > 8 * 1024 * 1024) break;
    }
    fclose(fp);
    char* src = nova_sb_take(&sb, NULL);
    if (!src) {
        runtime_error(eval, line, "Out of memory reading import");
        return;
    }
    /* 먼저 목록에 넣어서 서로 import 해도 무한히 돌지 않게 */
    char** np = (char**)realloc(mods->paths, sizeof(char*) * (size_t)(mods->count + 1));
    if (np) {
        mods->paths = np;
        mods->paths[mods->count] = nova_dup_n(path, (int)plen);
        if (mods->paths[mods->count]) mods->count++;
    }
    NovaLexer lx;
    nova_lexer_init(&lx, src);
    NovaParser ps;
    nova_parser_init(&ps, &lx);
    NovaProgram prog = nova_parse_program(&ps);
    if (ps.had_error) {
        char msg[256];
        snprintf(msg, sizeof msg, "Parse error in import '%s'", path);
        runtime_error(eval, line, msg);
    } else {
        NovaValue last = nova_eval_program(eval, &prog);
        nova_free_value(&last);
    }
    nova_free_program(&prog);
    free(src);
}

/* 바이트코드 컴파일러 · 실행기 (위의 내부 함수를 쓴다) */
#include "vm.h"
