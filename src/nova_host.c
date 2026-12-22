#include "nova_host.h"
#include "lexer.h"
#include "parser.h"
#include "mem.h"
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* MSVC 에는 S_ISDIR 가 없다 */
#if !defined(S_ISDIR) && defined(_S_IFMT) && defined(_S_IFDIR)
#define S_ISDIR(m) (((m) & _S_IFMT) == _S_IFDIR)
#endif

#define NOVA_HOST_MAX_SOURCE_BYTES ((size_t)(64U * 1024U * 1024U))

static int find_global_index(const NovaEnv* globals, const char* name) {
    if (!globals || !name) return -1;
    size_t len = strlen(name);
    if (len > INT_MAX) return -1;
    /* 전역 이름 색인(이름이 많으면 해시)을 쓴다. 이름은 겹치지 않아서 결과는 줄 단위로 찾던 때와 같다 */
    return nova_env_find_name(globals, name, (int)len);
}

static NovaValue make_number_val(double n) {
    NovaValue v;
    memset(&v, 0, sizeof(v));
    v.kind = VAL_NUMBER;
    v.as.number_val = n;
    return v;
}

static NovaValue make_string_val(const char* s) {
    NovaValue v;
    memset(&v, 0, sizeof(v));
    v.kind = VAL_STRING;
    size_t raw_len = s ? strlen(s) : 0;
    if (raw_len > (size_t)INT_MAX) {
        v.kind = VAL_NONE;
        return v;
    }
    int len = (int)raw_len;
    v.as.string_val.length = len;
    v.as.string_val.chars = (char*)malloc((size_t)len + 1);
    if (!v.as.string_val.chars) {
        v.kind = VAL_NONE;
        v.as.string_val.length = 0;
        return v;
    }
    if (len > 0) {
        memcpy(v.as.string_val.chars, s, (size_t)len);
    }
    v.as.string_val.chars[len] = '\0';
    return v;
}

static NovaValue make_native_val(NovaNativeFn fn) {
    NovaValue v;
    memset(&v, 0, sizeof(v));
    v.kind = VAL_NATIVE_FUNC;
    v.as.native_fn = fn;
    return v;
}

static int set_global_value(NovaEvaluator* eval, const char* name, NovaValue val) {
    if (!eval || !eval->globals || !name || name[0] == '\0') {
        nova_free_value(&val);
        return 0;
    }

    NovaEnv* g = eval->globals;
    int idx = find_global_index(g, name);
    if (idx >= 0) {
        nova_free_value(&g->values[idx]);
        g->values[idx] = val;
        return 1;
    }

    if (g->count >= g->capacity) {
        int next_cap = 8;
        if (g->capacity > 0) {
            if (g->capacity > INT_MAX / 2) {
                nova_free_value(&val);
                return 0;
            }
            next_cap = g->capacity * 2;
        }
        char** next_names = (char**)realloc(g->names, sizeof(char*) * (size_t)next_cap);
        if (!next_names) {
            nova_free_value(&val);
            return 0;
        }
        g->names = next_names;

        int* next_name_lens = (int*)realloc(g->name_lens, sizeof(int) * (size_t)next_cap);
        if (!next_name_lens) {
            nova_free_value(&val);
            return 0;
        }
        g->name_lens = next_name_lens;

        NovaValue* next_vals = (NovaValue*)realloc(g->values, sizeof(NovaValue) * (size_t)next_cap);
        if (!next_vals) {
            nova_free_value(&val);
            return 0;
        }
        g->values = next_vals;
        g->capacity = next_cap;
    }

    size_t len = strlen(name);
    if (len > INT_MAX) {
        nova_free_value(&val);
        return 0;
    }
    char* copy = (char*)malloc(len + 1);
    if (!copy) {
        nova_free_value(&val);
        return 0;
    }
    memcpy(copy, name, len + 1);
    g->names[g->count] = copy;
    g->name_lens[g->count] = (int)len;
    g->values[g->count] = val;
    g->count++;
    nova_env_index_add(g, g->count - 1);
    return 1;
}

void nova_host_set_userdata(NovaEvaluator* eval, void* user_data) {
    if (!eval) return;
    eval->user_data = user_data;
}

void* nova_host_get_userdata(const NovaEvaluator* eval) {
    if (!eval) return NULL;
    return eval->user_data;
}

int nova_host_register_fn(NovaEvaluator* eval, const char* name, NovaNativeFn fn) {
    if (!eval || !name || !fn) return 0;
    return set_global_value(eval, name, make_native_val(fn));
}

int nova_host_eval_string(NovaEvaluator* eval, const char* source) {
    if (!eval || !source) return 0;
    /* 호스트 호출마다 새로 시작: 이전 호출의 오류 때문에 계속 막히지 않게 (오류 내용은 last_error_msg 에 남음) */
    eval->had_error = 0;
    eval->caught_error = 0;
    eval->steps = 0;
    eval->aborted = 0;

    NovaLexer lexer;
    nova_lexer_init(&lexer, source);

    NovaParser parser;
    nova_parser_init(&parser, &lexer);

    NovaProgram program = nova_parse_program(&parser);
    int ok = 0;

    if (!parser.had_error) {
        NovaValue res = nova_eval_program(eval, &program);
        nova_free_value(&res);
        ok = !eval->had_error;
    }

    nova_free_program(&program);
    return ok;
}

int nova_host_eval_file(NovaEvaluator* eval, const char* path) {
    if (!eval || !path || path[0] == '\0') return 0;

    struct stat st;
    if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
        return 0;
    }

    FILE* fp = fopen(path, "rb");
    if (!fp) return 0;

    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return 0;
    }
    long raw_size = ftell(fp);
    if (raw_size < 0) {
        fclose(fp);
        return 0;
    }
    size_t size = (size_t)raw_size;
    if (size > NOVA_HOST_MAX_SOURCE_BYTES || size >= SIZE_MAX) {
        fclose(fp);
        return 0;
    }
    rewind(fp);

    char* buf = (char*)malloc(size + 1);
    if (!buf) {
        fclose(fp);
        return 0;
    }

    if (size > 0) {
        size_t read_n = fread(buf, 1, size, fp);
        if (read_n != size) {
            free(buf);
            fclose(fp);
            return 0;
        }
    }
    fclose(fp);
    buf[size] = '\0';

    int ok = nova_host_eval_string(eval, buf);
    if (size > 0) {
        memset(buf, 0xAA, size);
    }
    free(buf);
    return ok;
}

int nova_host_set_number(NovaEvaluator* eval, const char* name, double value) {
    return set_global_value(eval, name, make_number_val(value));
}

int nova_host_get_number(const NovaEvaluator* eval, const char* name, double* out_value) {
    if (!eval || !eval->globals || !name || !out_value) return 0;
    int idx = find_global_index(eval->globals, name);
    if (idx < 0 || eval->globals->values[idx].kind != VAL_NUMBER) return 0;
    *out_value = eval->globals->values[idx].as.number_val;
    return 1;
}

int nova_host_set_string(NovaEvaluator* eval, const char* name, const char* value) {
    NovaValue v = make_string_val(value);
    if (v.kind != VAL_STRING) {
        nova_free_value(&v);
        return 0;
    }
    return set_global_value(eval, name, v);
}

int nova_host_get_string(const NovaEvaluator* eval, const char* name, const char** out_chars, int* out_len) {
    if (!eval || !eval->globals || !name || !out_chars) return 0;
    int idx = find_global_index(eval->globals, name);
    if (idx < 0 || eval->globals->values[idx].kind != VAL_STRING) return 0;
    *out_chars = eval->globals->values[idx].as.string_val.chars;
    if (out_len) {
        *out_len = eval->globals->values[idx].as.string_val.length;
    }
    return 1;
}

int nova_host_call_func(NovaEvaluator* eval, const char* func_name,
                        int argc, const NovaValue* argv, NovaValue* out_result) {
    if (!eval || !eval->globals || !func_name) return 0;
    /* 한 번 오류가 나도 다음 프레임 호출은 다시 돈다 */
    eval->had_error = 0;
    eval->caught_error = 0;
    eval->steps = 0;
    eval->aborted = 0;
    int idx = find_global_index(eval->globals, func_name);
    if (idx < 0) return 0;

    NovaValue fn_val = eval->globals->values[idx];
    if (fn_val.kind != VAL_FUNC &&
        fn_val.kind != VAL_NATIVE_FUNC &&
        fn_val.kind != VAL_CLASS &&
        fn_val.kind != VAL_BOUND_METHOD) {
        return 0;
    }

    NovaValue res = nova_call_value(eval, fn_val, argc, argv, 0);
    if (eval->had_error) {
        nova_free_value(&res);
        return 0;
    }

    if (out_result) {
        *out_result = res;
    } else {
        nova_free_value(&res);
    }
    return 1;
}
/* 호스트 호출(eval_string · eval_file · call_func) 한 번에 실행할 수 있는 문장 수. 0 = 무제한 (기본).
   넘으면 "Step limit exceeded" 오류로 멈추고 try 로 잡을 수 없다 → 스크립트의 무한 루프가 게임을 멈추지 못한다 */
void nova_host_set_step_limit(NovaEvaluator* eval, long long max_steps) {
    if (!eval) return;
    eval->max_steps = max_steps > 0 ? max_steps : 0;
}

/* import "파일.nova" 기준 폴더. NULL 이면 import 끔 (기본) */
void nova_host_set_import_dir(NovaEvaluator* eval, const char* dir) {
    if (!eval) return;
    free((void*)eval->import_dir);
    eval->import_dir = dir ? nova_dup_n(dir, (int)strlen(dir)) : NULL;
}

/* ---- 손잡이로 부르기 (이름 찾기 한 번) ---- */
struct NovaHostFunc {
    char* name;
    int len;
    int slot; /* 전역 env 의 칸 번호 (이름이 맞는지 부를 때마다 확인) */
};

static int host_func_slot(const NovaEvaluator* eval, NovaHostFunc* fn) {
    const NovaEnv* g = eval->globals;
    if (!g) return -1;
    int s = fn->slot;
    if (s >= 0 && s < g->count && g->name_lens[s] == fn->len &&
        memcmp(g->names[s], fn->name, (size_t)fn->len) == 0) {
        return s;
    }
    s = nova_env_find_name(g, fn->name, fn->len);
    fn->slot = s;
    return s;
}

NovaHostFunc* nova_host_get_func(NovaEvaluator* eval, const char* func_name) {
    if (!eval || !eval->globals || !func_name) return NULL;
    size_t len = strlen(func_name);
    if (len > INT_MAX) return NULL;
    if (find_global_index(eval->globals, func_name) < 0) return NULL;
    NovaHostFunc* fn = (NovaHostFunc*)calloc(1, sizeof(NovaHostFunc));
    if (!fn) return NULL;
    fn->name = nova_dup_n(func_name, (int)len);
    if (!fn->name) {
        free(fn);
        return NULL;
    }
    fn->len = (int)len;
    fn->slot = -1;
    return fn;
}

void nova_host_func_free(NovaHostFunc* fn) {
    if (!fn) return;
    free(fn->name);
    free(fn);
}

int nova_host_call_cached(NovaEvaluator* eval, NovaHostFunc* fn,
                          int argc, const NovaValue* argv, NovaValue* out_result) {
    if (!eval || !eval->globals || !fn || argc < 0) return 0;
    eval->had_error = 0;
    eval->caught_error = 0;
    eval->steps = 0;
    eval->aborted = 0;
    int idx = host_func_slot(eval, fn);
    if (idx < 0) return 0;
    NovaValue fn_val = eval->globals->values[idx];
    if (fn_val.kind != VAL_FUNC && fn_val.kind != VAL_NATIVE_FUNC &&
        fn_val.kind != VAL_CLASS && fn_val.kind != VAL_BOUND_METHOD) {
        return 0;
    }
    NovaValue res = nova_call_value_quick(eval, fn_val, argc, argv);
    if (eval->had_error) {
        nova_free_value(&res);
        return 0;
    }
    if (out_result) *out_result = res;
    else nova_free_value(&res);
    return 1;
}

int nova_host_call_numbers(NovaEvaluator* eval, NovaHostFunc* fn,
                           int argc, const double* args, double* out_number) {
    if (argc < 0 || (argc > 0 && !args)) return 0;
    NovaValue buf[8];
    NovaValue* vals = NULL;
    if (argc > 0) {
        vals = argc > 8 ? (NovaValue*)calloc((size_t)argc, sizeof(NovaValue)) : buf;
        if (!vals) return 0;
        for (int i = 0; i < argc; i++) {
            vals[i].kind = VAL_NUMBER; /* 숫자는 kind 와 값만 쓰인다 */
            vals[i].as.number_val = args[i];
        }
    }
    NovaValue res;
    int ok = nova_host_call_cached(eval, fn, argc, vals, &res);
    if (vals && vals != buf) free(vals);
    if (!ok) return 0;
    if (res.kind == VAL_NUMBER && out_number) *out_number = res.as.number_val;
    nova_free_value(&res);
    return 1;
}

void nova_host_set_max_stack(size_t bytes) {
    nova_set_max_stack_bytes(bytes);
}

int nova_host_collect_garbage(NovaEvaluator* eval) {
    return eval && eval->globals ? nova_heap_collect(eval->globals->heap) : 0;
}

void nova_host_set_gc_threshold(NovaEvaluator* eval, int objects) {
    if (eval && eval->globals) nova_heap_set_threshold(eval->globals->heap, objects);
}
