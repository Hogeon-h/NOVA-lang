#include "eval.h"
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static NovaEnv* env_retain(NovaEnv* env);
static void env_release(NovaEnv* env);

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
    if (len < 0) len = 0;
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

static NovaList* list_new(int initial_capacity) {
    if (initial_capacity < 0) initial_capacity = 0;
    NovaList* list = (NovaList*)calloc(1, sizeof(NovaList));
    if (!list) return NULL;
    list->ref_count = 1;
    list->count = 0;
    list->capacity = initial_capacity;
    if (initial_capacity > 0) {
        list->items = (NovaValue*)calloc((size_t)initial_capacity, sizeof(NovaValue));
        if (!list->items) {
            free(list);
            return NULL;
        }
    }
    return list;
}

static NovaList* list_retain(NovaList* list) {
    if (!list || list->ref_count <= 0) return NULL;
    list->ref_count++;
    return list;
}

static void list_release(NovaList* list) {
    if (!list || list->ref_count <= 0) return;
    list->ref_count--;
    if (list->ref_count > 0) {
        return;
    }

    NovaValue* items = list->items;
    int count = list->count;
    list->items = NULL;
    list->count = 0;
    list->capacity = 0;

    for (int i = 0; i < count; i++) {
        nova_free_value(&items[i]);
    }
    free(items);
    free(list);
}

static NovaValue val_list_take(NovaList* list) {
    NovaValue v;
    memset(&v, 0, sizeof(v));
    if (!list) {
        v.kind = VAL_NONE;
        return v;
    }
    v.kind = VAL_LIST;
    v.as.list_val = list;
    return v;
}

static NovaValue val_func(const NovaStmt* decl, NovaEnv* closure) {
    NovaValue v;
    memset(&v, 0, sizeof(v));
    v.kind = VAL_FUNC;
    v.as.func_val.decl = decl;
    v.as.func_val.closure = env_retain(closure);
    if (decl) {
        ((NovaStmt*)decl)->ref_count++;
    }
    return v;
}

static NovaValue clone_value(NovaValue src) {
    if (src.kind == VAL_STRING) {
        return val_string_n(src.as.string_val.chars, src.as.string_val.length);
    }
    if (src.kind == VAL_LIST) {
        NovaValue out = src;
        out.as.list_val = list_retain(src.as.list_val);
        if (!out.as.list_val) {
            out.kind = VAL_NONE;
        }
        return out;
    }
    if (src.kind == VAL_FUNC) {
        if (src.as.func_val.decl) {
            ((NovaStmt*)src.as.func_val.decl)->ref_count++;
        }
        env_retain(src.as.func_val.closure);
    }
    return src;
}

void nova_free_value(NovaValue* val) {
    if (!val) return;
    if (val->kind == VAL_STRING) {
        free(val->as.string_val.chars);
        val->as.string_val.chars = NULL;
        val->as.string_val.length = 0;
    } else if (val->kind == VAL_LIST) {
        list_release(val->as.list_val);
        val->as.list_val = NULL;
    } else if (val->kind == VAL_FUNC) {
        nova_free_stmt((NovaStmt*)val->as.func_val.decl);
        env_release(val->as.func_val.closure);
        val->as.func_val.decl = NULL;
        val->as.func_val.closure = NULL;
    }
    val->kind = VAL_NONE;
}

static int list_append(NovaList* list, NovaValue item) {
    if (!list || list->ref_count <= 0) return 0;
    if (list->count >= list->capacity) {
        int next_cap = list->capacity == 0 ? 4 : list->capacity * 2;
        NovaValue* next_items = (NovaValue*)realloc(
            list->items, sizeof(NovaValue) * (size_t)next_cap);
        if (!next_items) return 0;
        list->items = next_items;
        list->capacity = next_cap;
    }
    list->items[list->count] = clone_value(item);
    list->count++;
    return 1;
}

static int list_insert_at(NovaList* list, int idx, NovaValue item) {
    if (!list || list->ref_count <= 0 || idx < 0 || idx > list->count) return 0;
    if (list->count >= list->capacity) {
        int next_cap = list->capacity == 0 ? 4 : list->capacity * 2;
        NovaValue* next_items = (NovaValue*)realloc(
            list->items, sizeof(NovaValue) * (size_t)next_cap);
        if (!next_items) return 0;
        list->items = next_items;
        list->capacity = next_cap;
    }
    if (idx < list->count) {
        memmove(&list->items[idx + 1], &list->items[idx],
                sizeof(NovaValue) * (size_t)(list->count - idx));
    }
    list->items[idx] = clone_value(item);
    list->count++;
    return 1;
}

static void list_clear_items(NovaList* list) {
    if (!list || list->ref_count <= 0) return;
    for (int i = 0; i < list->count; i++) {
        nova_free_value(&list->items[i]);
    }
    list->count = 0;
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
        case VAL_LIST:
        case VAL_FUNC:
        case VAL_NATIVE_FUNC:
            return 1;
        default:
            return 0;
    }
}

static void print_value_inner(NovaValue val, int in_list) {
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
            if (in_list) {
                printf("\"%.*s\"", val.as.string_val.length, val.as.string_val.chars);
            } else {
                printf("%.*s", val.as.string_val.length, val.as.string_val.chars);
            }
            break;
        case VAL_LIST: {
            putchar('[');
            if (val.as.list_val) {
                for (int i = 0; i < val.as.list_val->count; i++) {
                    if (i > 0) printf(", ");
                    print_value_inner(val.as.list_val->items[i], 1);
                }
            }
            putchar(']');
            break;
        }
        case VAL_FUNC:
        case VAL_NATIVE_FUNC:
            printf("<function>");
            break;
    }
}

void nova_print_value(NovaValue val) {
    print_value_inner(val, 0);
}

/* --- Environment (Scope) --- */

static NovaEnv* env_retain(NovaEnv* env) {
    if (!env || env->ref_count <= 0) return NULL;
    env->ref_count++;
    return env;
}

static void env_clear_entries(NovaEnv* env) {
    if (!env) return;

    char** names = env->names;
    NovaValue* values = env->values;
    int count = env->count;

    env->names = NULL;
    env->values = NULL;
    env->count = 0;
    env->capacity = 0;

    for (int i = 0; i < count; i++) {
        free(names[i]);
        nova_free_value(&values[i]);
    }
    free(names);
    free(values);
}

static void env_dispose(NovaEnv* env) {
    if (!env) return;

    NovaEnv* parent = env->parent;
    env->parent = NULL;

    env_clear_entries(env);
    free(env);

    env_release(parent);
}

static void env_release(NovaEnv* env) {
    if (!env || env->ref_count <= 0) return;
    env->ref_count--;
    if (env->ref_count == 0) {
        env_dispose(env);
    }
}

static NovaEnv* env_new(NovaEnv* parent) {
    NovaEnv* env = (NovaEnv*)calloc(1, sizeof(NovaEnv));
    if (!env) return NULL;
    env->parent = env_retain(parent);
    env->ref_count = 1;
    return env;
}

static char* dup_n(const char* s, int len) {
    if (len < 0) len = 0;
    char* out = (char*)malloc((size_t)len + 1);
    if (!out) return NULL;
    if (len > 0 && s != NULL) {
        memcpy(out, s, (size_t)len);
    }
    out[len] = '\0';
    return out;
}

static int env_find_local(const NovaEnv* env, const char* name, int len) {
    if (!env || !name || len < 0) return -1;
    for (int i = 0; i < env->count; i++) {
        if ((int)strlen(env->names[i]) == len &&
            strncmp(env->names[i], name, (size_t)len) == 0) {
            return i;
        }
    }
    return -1;
}

static void env_set_local(NovaEnv* env, const char* name, int len, NovaValue value) {
    if (!env || !name || len < 0) return;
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
    if (!env || !name || len < 0 || !out) return 0;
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
        case VAL_LIST: {
            if (a.as.list_val == b.as.list_val) return 1;
            if (!a.as.list_val || !b.as.list_val) return 0;
            if (a.as.list_val->count != b.as.list_val->count) return 0;
            for (int i = 0; i < a.as.list_val->count; i++) {
                if (!values_equal(a.as.list_val->items[i], b.as.list_val->items[i])) {
                    return 0;
                }
            }
            return 1;
        }
        case VAL_FUNC:
            return a.as.func_val.decl == b.as.func_val.decl;
        case VAL_NATIVE_FUNC:
            return a.as.native_fn == b.as.native_fn;
    }
    return 0;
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
    NovaList* out = list_new(src->count > 0 ? src->count : 0);
    if (!out) return NULL;
    for (int i = src->count - 1; i >= 0; i--) {
        if (!list_append(out, src->items[i])) {
            list_release(out);
            return NULL;
        }
    }
    return out;
}

static NovaList* list_unique_new(const NovaList* src) {
    if (!src || src->ref_count <= 0) return NULL;
    NovaList* out = list_new(src->count > 0 ? src->count : 0);
    if (!out) return NULL;
    for (int i = 0; i < src->count; i++) {
        if (!list_contains_value(out, src->items[i])) {
            if (!list_append(out, src->items[i])) {
                list_release(out);
                return NULL;
            }
        }
    }
    return out;
}

static NovaValue string_reverse_val(const char* chars, int len) {
    if (!chars || len <= 0) {
        return val_string_n("", 0);
    }
    char* buf = (char*)malloc((size_t)len + 1);
    if (!buf) {
        return val_none();
    }
    for (int i = 0; i < len; i++) {
        buf[i] = chars[len - 1 - i];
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
    if (count == 0 || !chars || len <= 0) {
        return val_string_n("", 0);
    }
    long total_long = (long)len * count;
    if (total_long < 0 || total_long > INT_MAX) {
        return val_none();
    }
    int total = (int)total_long;
    char* buf = (char*)malloc((size_t)total + 1);
    if (!buf) {
        return val_none();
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
        return list_new(0);
    }

    int cap = (int)(e - s);
    NovaList* out = list_new(cap);
    if (!out) return NULL;

    for (long i = s; i < e; i++) {
        if (!list_append(out, src->items[i])) {
            list_release(out);
            return NULL;
        }
    }
    return out;
}

static NovaValue string_slice_val(const char* chars, int len, long start_raw, long end_raw, int has_end) {
    long s = 0, e = 0;
    normalize_slice_bounds(len, start_raw, end_raw, has_end, &s, &e);
    if (e <= s) {
        return val_string_n("", 0);
    }
    const char* base = chars ? (chars + s) : "";
    return val_string_n(base, (int)(e - s));
}

static NovaValue string_case_val(const char* chars, int len, int to_upper) {
    NovaValue out = val_string_n(chars, len);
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
        return val_string_n("", 0);
    }
    int start = 0;
    int end = len;
    while (start < end && isspace((unsigned char)chars[start])) {
        start++;
    }
    while (end > start && isspace((unsigned char)chars[end - 1])) {
        end--;
    }
    return val_string_n(chars + start, end - start);
}

static NovaList* string_split_list(const char* src, int src_len, const char* sep, int sep_len) {
    NovaList* list = list_new(4);
    if (!list) return NULL;

    const char* s = src ? src : "";
    if (sep_len <= 0) {
        for (int i = 0; i < src_len; i++) {
            NovaValue part = val_string_n(s + i, 1);
            if (!list_append(list, part)) {
                nova_free_value(&part);
                list_release(list);
                return NULL;
            }
            nova_free_value(&part);
        }
        return list;
    }

    int pos = 0;
    while (pos <= src_len) {
        int found = -1;
        for (int i = pos; i <= src_len - sep_len; i++) {
            if (memcmp(s + i, sep, (size_t)sep_len) == 0) {
                found = i;
                break;
            }
        }
        if (found < 0) {
            NovaValue part = val_string_n(s + pos, src_len - pos);
            if (!list_append(list, part)) {
                nova_free_value(&part);
                list_release(list);
                return NULL;
            }
            nova_free_value(&part);
            break;
        }
        NovaValue part = val_string_n(s + pos, found - pos);
        if (!list_append(list, part)) {
            nova_free_value(&part);
            list_release(list);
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
        return val_string_n(s, src_len);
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
        return val_string_n(s, src_len);
    }

    long out_len_long = (long)src_len + (long)count * ((long)new_len - (long)old_len);
    if (out_len_long < 0 || out_len_long > INT_MAX) {
        return val_none();
    }
    int out_len = (int)out_len_long;
    char* buf = (char*)malloc((size_t)out_len + 1);
    if (!buf) {
        return val_none();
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
    char tmp[128];
    if (v.kind == VAL_STRING) {
        int len = v.as.string_val.length;
        char* s = dup_n(v.as.string_val.chars, len);
        if (s && out_len) *out_len = len;
        return s;
    }
    if (v.kind == VAL_NUMBER) {
        if (fabs(v.as.number_val - trunc(v.as.number_val)) < 1e-12) {
            snprintf(tmp, sizeof(tmp), "%.0f", v.as.number_val);
        } else {
            snprintf(tmp, sizeof(tmp), "%g", v.as.number_val);
        }
        int len = (int)strlen(tmp);
        char* s = dup_n(tmp, len);
        if (s && out_len) *out_len = len;
        return s;
    }
    if (v.kind == VAL_BOOL) {
        const char* b = v.as.bool_val ? "True" : "False";
        int len = (int)strlen(b);
        char* s = dup_n(b, len);
        if (s && out_len) *out_len = len;
        return s;
    }
    if (v.kind == VAL_NONE) {
        int len = 4;
        char* s = dup_n("None", len);
        if (s && out_len) *out_len = len;
        return s;
    }
    return NULL;
}

static NovaValue list_join_val(const NovaList* list, const char* sep, int sep_len) {
    if (!list || list->ref_count <= 0) return val_none();
    if (list->count == 0) return val_string_n("", 0);

    int n = list->count;
    char** pieces = (char**)calloc((size_t)n, sizeof(char*));
    int* piece_lens = (int*)calloc((size_t)n, sizeof(int));
    if (!pieces || !piece_lens) {
        free(pieces);
        free(piece_lens);
        return val_none();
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

    NovaValue res = val_none();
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
        case VAL_NATIVE_FUNC: return "func";
    }
    return "none";
}

static NovaValue eval_binary(NovaEvaluator* eval, NovaEnv* env, const NovaExpr* expr) {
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

    NovaValue left = eval_expr(eval, env, expr->as.binary.left);
    if (eval->had_error) {
        nova_free_value(&left);
        return val_none();
    }

    NovaValue right = eval_expr(eval, env, expr->as.binary.right);
    if (eval->had_error) {
        nova_free_value(&right);
        nova_free_value(&left);
        return val_none();
    }

    NovaValue res = val_none();

    if (op == TOK_EQ) {
        res = val_bool(values_equal(left, right));
    } else if (op == TOK_NEQ) {
        res = val_bool(!values_equal(left, right));
    } else if (op == TOK_IN) {
        if (right.kind == VAL_LIST) {
            res = val_bool(list_contains_value(right.as.list_val, left));
        } else if (right.kind == VAL_STRING) {
            if (left.kind != VAL_STRING) {
                runtime_error(eval, expr->line, "'in' on a string requires a string left operand");
            } else {
                int found = string_contains_bytes(
                    right.as.string_val.chars, right.as.string_val.length,
                    left.as.string_val.chars, left.as.string_val.length);
                res = val_bool(found);
            }
        } else {
            runtime_error(eval, expr->line, "'in' requires a list or string on the right");
        }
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

    const char* const* params = fn_decl->as.func_def.params;
    const int* param_lens = fn_decl->as.func_def.param_lengths;
    if (expected_params > 0 && (!params || !param_lens)) {
        runtime_error(eval, line, "Invalid function parameter metadata");
        return val_none();
    }

    NovaEnv* parent_env = callee.as.func_val.closure ? callee.as.func_val.closure : eval->globals;
    NovaEnv* call_env = env_new(parent_env);
    if (!call_env) {
        runtime_error(eval, line, "Out of memory creating function call scope");
        return val_none();
    }

    for (int i = 0; i < expected_params; i++) {
        NovaValue arg_copy = (argc > 0 && argv && i < argc) ? clone_value(argv[i]) : val_none();
        env_set_local(call_env, params[i], param_lens[i], arg_copy);
        nova_free_value(&arg_copy);
    }

    NovaExecResult body_res = exec_stmt(eval, call_env, fn_decl->as.func_def.body);
    NovaValue ret_val = val_none();
    if (body_res.flow == FLOW_RETURN) {
        ret_val = body_res.value;
    } else {
        nova_free_value(&body_res.value);
        if (body_res.flow == FLOW_BREAK || body_res.flow == FLOW_CONTINUE) {
            runtime_error(eval, line, "Loop control statement used outside of a loop");
        }
    }

    env_release(call_env);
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

    /* Built-in: type(val) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 4 &&
        strncmp(expr->as.call.callee->as.ident.start, "type", 4) == 0) {
        if (expr->as.call.arg_count != 1) {
            runtime_error(eval, expr->line, "type() takes 1 argument");
            return val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return val_none();
        }
        const char* tname = type_name_of_value(target);
        NovaValue res = val_string_n(tname, (int)strlen(tname));
        nova_free_value(&target);
        return res;
    }

    /* Built-in: str(val) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 3 &&
        strncmp(expr->as.call.callee->as.ident.start, "str", 3) == 0) {
        if (expr->as.call.arg_count != 1) {
            runtime_error(eval, expr->line, "str() takes 1 argument");
            return val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return val_none();
        }
        int slen = 0;
        char* s = value_to_cstr_alloc(target, &slen);
        NovaValue res = val_none();
        if (!s) {
            runtime_error(eval, expr->line, "str() failed to convert value");
        } else {
            res = val_string_n(s, slen);
            free(s);
        }
        nova_free_value(&target);
        return res;
    }

    /* Built-in: num(val) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 3 &&
        strncmp(expr->as.call.callee->as.ident.start, "num", 3) == 0) {
        if (expr->as.call.arg_count != 1) {
            runtime_error(eval, expr->line, "num() takes 1 argument");
            return val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return val_none();
        }
        NovaValue res = val_none();
        if (target.kind == VAL_NUMBER) {
            res = val_number(target.as.number_val);
        } else if (target.kind == VAL_BOOL) {
            res = val_number(target.as.bool_val ? 1.0 : 0.0);
        } else if (target.kind == VAL_STRING) {
            char* s = dup_n(target.as.string_val.chars, target.as.string_val.length);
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
                        res = val_number(parsed);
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

    /* Built-in: reverse(list_or_str) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 7 &&
        strncmp(expr->as.call.callee->as.ident.start, "reverse", 7) == 0) {
        if (expr->as.call.arg_count != 1) {
            runtime_error(eval, expr->line, "reverse() takes 1 argument");
            return val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return val_none();
        }
        NovaValue res = val_none();
        if (target.kind == VAL_LIST && target.as.list_val && target.as.list_val->ref_count > 0) {
            NovaList* rev = list_reverse_new(target.as.list_val);
            if (!rev) {
                runtime_error(eval, expr->line, "Out of memory reversing list");
            } else {
                res = val_list_take(rev);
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

    /* Built-in: unique(list) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 6 &&
        strncmp(expr->as.call.callee->as.ident.start, "unique", 6) == 0) {
        if (expr->as.call.arg_count != 1) {
            runtime_error(eval, expr->line, "unique() takes 1 argument");
            return val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return val_none();
        }
        NovaValue res = val_none();
        if (target.kind != VAL_LIST || !target.as.list_val || target.as.list_val->ref_count <= 0) {
            runtime_error(eval, expr->line, "unique() requires a list");
        } else {
            NovaList* uniq = list_unique_new(target.as.list_val);
            if (!uniq) {
                runtime_error(eval, expr->line, "Out of memory creating unique list");
            } else {
                res = val_list_take(uniq);
            }
        }
        nova_free_value(&target);
        return res;
    }

    /* Built-in: abs(n) / floor(n) / ceil(n) / round(n) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        ((expr->as.call.callee->as.ident.length == 3 &&
          strncmp(expr->as.call.callee->as.ident.start, "abs", 3) == 0) ||
         (expr->as.call.callee->as.ident.length == 5 &&
          (strncmp(expr->as.call.callee->as.ident.start, "floor", 5) == 0 ||
           strncmp(expr->as.call.callee->as.ident.start, "ceil", 4) == 0 ||
           strncmp(expr->as.call.callee->as.ident.start, "round", 5) == 0)) ||
         (expr->as.call.callee->as.ident.length == 4 &&
          strncmp(expr->as.call.callee->as.ident.start, "ceil", 4) == 0))) {
        const char* name = expr->as.call.callee->as.ident.start;
        int len = expr->as.call.callee->as.ident.length;
        if (expr->as.call.arg_count != 1) {
            runtime_error(eval, expr->line, "Math function takes 1 argument");
            return val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return val_none();
        }
        NovaValue res = val_none();
        if (target.kind != VAL_NUMBER) {
            runtime_error(eval, expr->line, "Math function requires a number");
        } else {
            double x = target.as.number_val;
            if (len == 3 && strncmp(name, "abs", 3) == 0) {
                res = val_number(fabs(x));
            } else if (len == 5 && strncmp(name, "floor", 5) == 0) {
                res = val_number(floor(x));
            } else if (len == 4 && strncmp(name, "ceil", 4) == 0) {
                res = val_number(ceil(x));
            } else {
                res = val_number(round(x));
            }
        }
        nova_free_value(&target);
        return res;
    }

    /* Built-in: count(list_or_str, needle) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 5 &&
        strncmp(expr->as.call.callee->as.ident.start, "count", 5) == 0) {
        if (expr->as.call.arg_count != 2) {
            runtime_error(eval, expr->line, "count() takes 2 arguments");
            return val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return val_none();
        }
        NovaValue needle = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&needle);
            nova_free_value(&target);
            return val_none();
        }
        NovaValue res = val_none();
        if (target.kind == VAL_LIST && target.as.list_val && target.as.list_val->ref_count > 0) {
            res = val_number((double)list_count_value(target.as.list_val, needle));
        } else if (target.kind == VAL_STRING) {
            if (needle.kind != VAL_STRING) {
                runtime_error(eval, expr->line, "count() on a string requires a string needle");
            } else {
                res = val_number((double)string_count_bytes(
                    target.as.string_val.chars, target.as.string_val.length,
                    needle.as.string_val.chars, needle.as.string_val.length));
            }
        } else {
            runtime_error(eval, expr->line, "count() first argument must be a list or string");
        }
        nova_free_value(&needle);
        nova_free_value(&target);
        return res;
    }

    /* Built-in: find(list_or_str, needle) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 4 &&
        strncmp(expr->as.call.callee->as.ident.start, "find", 4) == 0) {
        if (expr->as.call.arg_count != 2) {
            runtime_error(eval, expr->line, "find() takes 2 arguments");
            return val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return val_none();
        }
        NovaValue needle = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&needle);
            nova_free_value(&target);
            return val_none();
        }
        NovaValue res = val_none();
        if (target.kind == VAL_LIST && target.as.list_val && target.as.list_val->ref_count > 0) {
            res = val_number((double)list_find_index(target.as.list_val, needle));
        } else if (target.kind == VAL_STRING) {
            if (needle.kind != VAL_STRING) {
                runtime_error(eval, expr->line, "find() on a string requires a string needle");
            } else {
                res = val_number((double)string_find_bytes(
                    target.as.string_val.chars, target.as.string_val.length,
                    needle.as.string_val.chars, needle.as.string_val.length));
            }
        } else {
            runtime_error(eval, expr->line, "find() first argument must be a list or string");
        }
        nova_free_value(&needle);
        nova_free_value(&target);
        return res;
    }

    /* Built-in: repeat(str, count) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 6 &&
        strncmp(expr->as.call.callee->as.ident.start, "repeat", 6) == 0) {
        if (expr->as.call.arg_count != 2) {
            runtime_error(eval, expr->line, "repeat() takes 2 arguments");
            return val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return val_none();
        }
        NovaValue cnt_val = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&cnt_val);
            nova_free_value(&target);
            return val_none();
        }
        NovaValue res = val_none();
        if (target.kind != VAL_STRING) {
            runtime_error(eval, expr->line, "repeat() first argument must be a string");
        } else if (cnt_val.kind != VAL_NUMBER) {
            runtime_error(eval, expr->line, "repeat() count must be a number");
        } else {
            double raw = cnt_val.as.number_val;
            long count = (long)trunc(raw);
            if (fabs(raw - (double)count) >= 1e-12 || count < 0) {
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

    /* Built-in: sum(list) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 3 &&
        strncmp(expr->as.call.callee->as.ident.start, "sum", 3) == 0) {
        if (expr->as.call.arg_count != 1) {
            runtime_error(eval, expr->line, "sum() takes 1 argument");
            return val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return val_none();
        }
        NovaValue res = val_none();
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
                res = val_number(acc);
            }
        }
        nova_free_value(&target);
        return res;
    }

    /* Built-in: min(list) / max(list) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 3 &&
        (strncmp(expr->as.call.callee->as.ident.start, "min", 3) == 0 ||
         strncmp(expr->as.call.callee->as.ident.start, "max", 3) == 0)) {
        int is_min = (strncmp(expr->as.call.callee->as.ident.start, "min", 3) == 0);
        if (expr->as.call.arg_count != 1) {
            runtime_error(eval, expr->line, is_min ? "min() takes 1 argument" : "max() takes 1 argument");
            return val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return val_none();
        }
        NovaValue res = val_none();
        if (target.kind != VAL_LIST || !target.as.list_val || target.as.list_val->ref_count <= 0) {
            runtime_error(eval, expr->line, is_min ? "min() requires a list" : "max() requires a list");
        } else if (target.as.list_val->count <= 0) {
            runtime_error(eval, expr->line, is_min ? "min() of an empty list" : "max() of an empty list");
        } else {
            int ok = 1;
            if (target.as.list_val->items[0].kind != VAL_NUMBER) {
                ok = 0;
            }
            double best = ok ? target.as.list_val->items[0].as.number_val : 0.0;
            for (int i = 1; ok && i < target.as.list_val->count; i++) {
                if (target.as.list_val->items[i].kind != VAL_NUMBER) {
                    ok = 0;
                    break;
                }
                double cur = target.as.list_val->items[i].as.number_val;
                if (is_min ? (cur < best) : (cur > best)) {
                    best = cur;
                }
            }
            if (!ok) {
                runtime_error(eval, expr->line, is_min ? "min() requires a list of numbers" : "max() requires a list of numbers");
            } else {
                res = val_number(best);
            }
        }
        nova_free_value(&target);
        return res;
    }

    /* Built-in: len(target) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 3 &&
        strncmp(expr->as.call.callee->as.ident.start, "len", 3) == 0) {
        if (expr->as.call.arg_count != 1) {
            runtime_error(eval, expr->line, "len() takes exactly 1 argument");
            return val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return val_none();
        }
        NovaValue res = val_none();
        if (target.kind == VAL_LIST && target.as.list_val && target.as.list_val->ref_count > 0) {
            res = val_number((double)target.as.list_val->count);
        } else if (target.kind == VAL_STRING) {
            res = val_number((double)target.as.string_val.length);
        } else {
            runtime_error(eval, expr->line, "len() requires a list or string");
        }
        nova_free_value(&target);
        return res;
    }

    /* Built-in: push(list, value) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 4 &&
        strncmp(expr->as.call.callee->as.ident.start, "push", 4) == 0) {
        if (expr->as.call.arg_count != 2) {
            runtime_error(eval, expr->line, "push() takes exactly 2 arguments");
            return val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return val_none();
        }
        NovaValue item = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&item);
            nova_free_value(&target);
            return val_none();
        }
        if (target.kind != VAL_LIST || !target.as.list_val || target.as.list_val->ref_count <= 0) {
            runtime_error(eval, expr->line, "push() first argument must be a list");
        } else if (!list_append(target.as.list_val, item)) {
            runtime_error(eval, expr->line, "Out of memory pushing to list");
        }
        nova_free_value(&item);
        nova_free_value(&target);
        return val_none();
    }

    /* Built-in: pop(list) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 3 &&
        strncmp(expr->as.call.callee->as.ident.start, "pop", 3) == 0) {
        if (expr->as.call.arg_count != 1) {
            runtime_error(eval, expr->line, "pop() takes exactly 1 argument");
            return val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return val_none();
        }
        NovaValue popped = val_none();
        if (target.kind != VAL_LIST || !target.as.list_val || target.as.list_val->ref_count <= 0) {
            runtime_error(eval, expr->line, "pop() requires a list");
        } else if (target.as.list_val->count <= 0) {
            runtime_error(eval, expr->line, "pop() from an empty list");
        } else {
            NovaList* list = target.as.list_val;
            int last_idx = list->count - 1;
            popped = clone_value(list->items[last_idx]);
            nova_free_value(&list->items[last_idx]);
            list->count--;
        }
        nova_free_value(&target);
        return popped;
    }

    /* Built-in: clear(list) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 5 &&
        strncmp(expr->as.call.callee->as.ident.start, "clear", 5) == 0) {
        if (expr->as.call.arg_count != 1) {
            runtime_error(eval, expr->line, "clear() takes exactly 1 argument");
            return val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return val_none();
        }
        if (target.kind != VAL_LIST || !target.as.list_val || target.as.list_val->ref_count <= 0) {
            runtime_error(eval, expr->line, "clear() requires a list");
        } else {
            list_clear_items(target.as.list_val);
        }
        nova_free_value(&target);
        return val_none();
    }

    /* Built-in: contains(list, value) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 8 &&
        strncmp(expr->as.call.callee->as.ident.start, "contains", 8) == 0) {
        if (expr->as.call.arg_count != 2) {
            runtime_error(eval, expr->line, "contains() takes exactly 2 arguments");
            return val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return val_none();
        }
        NovaValue item = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&item);
            nova_free_value(&target);
            return val_none();
        }
        NovaValue res = val_none();
        if (target.kind != VAL_LIST || !target.as.list_val || target.as.list_val->ref_count <= 0) {
            runtime_error(eval, expr->line, "contains() first argument must be a list");
        } else {
            res = val_bool(list_contains_value(target.as.list_val, item));
        }
        nova_free_value(&item);
        nova_free_value(&target);
        return res;
    }

    /* Built-in: insert(list, index, value) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 6 &&
        strncmp(expr->as.call.callee->as.ident.start, "insert", 6) == 0) {
        if (expr->as.call.arg_count != 3) {
            runtime_error(eval, expr->line, "insert() takes exactly 3 arguments");
            return val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return val_none();
        }
        NovaValue idx_val = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&idx_val);
            nova_free_value(&target);
            return val_none();
        }
        NovaValue item = eval_expr(eval, env, expr->as.call.args[2]);
        if (eval->had_error) {
            nova_free_value(&item);
            nova_free_value(&idx_val);
            nova_free_value(&target);
            return val_none();
        }

        if (target.kind != VAL_LIST || !target.as.list_val || target.as.list_val->ref_count <= 0) {
            runtime_error(eval, expr->line, "insert() first argument must be a list");
        } else if (idx_val.kind != VAL_NUMBER) {
            runtime_error(eval, expr->line, "insert() index must be a number");
        } else {
            double raw = idx_val.as.number_val;
            long idx = (long)trunc(raw);
            NovaList* list = target.as.list_val;
            if (fabs(raw - (double)idx) >= 1e-12 || idx < 0 || idx > list->count) {
                runtime_error(eval, expr->line, "insert() index out of range");
            } else if (!list_insert_at(list, (int)idx, item)) {
                runtime_error(eval, expr->line, "Out of memory inserting into list");
            }
        }

        nova_free_value(&item);
        nova_free_value(&idx_val);
        nova_free_value(&target);
        return val_none();
    }

    /* Built-in: index(list, value) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 5 &&
        strncmp(expr->as.call.callee->as.ident.start, "index", 5) == 0) {
        if (expr->as.call.arg_count != 2) {
            runtime_error(eval, expr->line, "index() takes exactly 2 arguments");
            return val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return val_none();
        }
        NovaValue item = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&item);
            nova_free_value(&target);
            return val_none();
        }

        NovaValue res = val_none();
        if (target.kind != VAL_LIST || !target.as.list_val || target.as.list_val->ref_count <= 0) {
            runtime_error(eval, expr->line, "index() first argument must be a list");
        } else {
            res = val_number((double)list_find_index(target.as.list_val, item));
        }

        nova_free_value(&item);
        nova_free_value(&target);
        return res;
    }

    /* Built-in: remove(list, value) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 6 &&
        strncmp(expr->as.call.callee->as.ident.start, "remove", 6) == 0) {
        if (expr->as.call.arg_count != 2) {
            runtime_error(eval, expr->line, "remove() takes exactly 2 arguments");
            return val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return val_none();
        }
        NovaValue item = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&item);
            nova_free_value(&target);
            return val_none();
        }

        NovaValue res = val_none();
        if (target.kind != VAL_LIST || !target.as.list_val || target.as.list_val->ref_count <= 0) {
            runtime_error(eval, expr->line, "remove() first argument must be a list");
        } else {
            res = val_bool(list_remove_value(target.as.list_val, item));
        }

        nova_free_value(&item);
        nova_free_value(&target);
        return res;
    }

    /* Built-in: slice(list_or_str, start[, end]) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 5 &&
        strncmp(expr->as.call.callee->as.ident.start, "slice", 5) == 0) {
        int argc = expr->as.call.arg_count;
        if (argc < 2 || argc > 3) {
            runtime_error(eval, expr->line, "slice() takes 2 or 3 arguments");
            return val_none();
        }

        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return val_none();
        }

        NovaValue start_val = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&start_val);
            nova_free_value(&target);
            return val_none();
        }

        NovaValue end_val = val_none();
        if (argc == 3) {
            end_val = eval_expr(eval, env, expr->as.call.args[2]);
            if (eval->had_error) {
                nova_free_value(&end_val);
                nova_free_value(&start_val);
                nova_free_value(&target);
                return val_none();
            }
        }

        NovaValue res = val_none();
        int is_list = (target.kind == VAL_LIST && target.as.list_val && target.as.list_val->ref_count > 0);
        int is_str = (target.kind == VAL_STRING);

        if (!is_list && !is_str) {
            runtime_error(eval, expr->line, "slice() first argument must be a list or string");
        } else if (start_val.kind != VAL_NUMBER || (argc == 3 && end_val.kind != VAL_NUMBER)) {
            runtime_error(eval, expr->line, "slice() start and end must be numbers");
        } else {
            double s_raw = start_val.as.number_val;
            long s_idx = (long)trunc(s_raw);
            int valid = fabs(s_raw - (double)s_idx) < 1e-12;
            long e_idx = 0;
            if (valid && argc == 3) {
                double e_raw = end_val.as.number_val;
                e_idx = (long)trunc(e_raw);
                valid = fabs(e_raw - (double)e_idx) < 1e-12;
            }

            if (!valid) {
                runtime_error(eval, expr->line, "slice() indices must be integers");
            } else if (is_list) {
                NovaList* sliced = list_slice(target.as.list_val, s_idx, e_idx, argc == 3);
                if (!sliced) {
                    runtime_error(eval, expr->line, "Out of memory slicing list");
                } else {
                    res = val_list_take(sliced);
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

    /* Built-in: upper(str) / lower(str) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 5 &&
        (strncmp(expr->as.call.callee->as.ident.start, "upper", 5) == 0 ||
         strncmp(expr->as.call.callee->as.ident.start, "lower", 5) == 0)) {
        const char* fn_name = expr->as.call.callee->as.ident.start;
        int to_upper = (strncmp(fn_name, "upper", 5) == 0);
        if (expr->as.call.arg_count != 1) {
            runtime_error(eval, expr->line, to_upper ? "upper() takes 1 argument" : "lower() takes 1 argument");
            return val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return val_none();
        }
        NovaValue res = val_none();
        if (target.kind != VAL_STRING) {
            runtime_error(eval, expr->line, to_upper ? "upper() requires a string" : "lower() requires a string");
        } else {
            res = string_case_val(target.as.string_val.chars, target.as.string_val.length, to_upper);
        }
        nova_free_value(&target);
        return res;
    }

    /* Built-in: trim(str) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 4 &&
        strncmp(expr->as.call.callee->as.ident.start, "trim", 4) == 0) {
        if (expr->as.call.arg_count != 1) {
            runtime_error(eval, expr->line, "trim() takes 1 argument");
            return val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return val_none();
        }
        NovaValue res = val_none();
        if (target.kind != VAL_STRING) {
            runtime_error(eval, expr->line, "trim() requires a string");
        } else {
            res = string_trim_val(target.as.string_val.chars, target.as.string_val.length);
        }
        nova_free_value(&target);
        return res;
    }

    /* Built-in: split(str, sep) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 5 &&
        strncmp(expr->as.call.callee->as.ident.start, "split", 5) == 0) {
        if (expr->as.call.arg_count != 2) {
            runtime_error(eval, expr->line, "split() takes 2 arguments");
            return val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return val_none();
        }
        NovaValue sep = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&sep);
            nova_free_value(&target);
            return val_none();
        }
        NovaValue res = val_none();
        if (target.kind != VAL_STRING || sep.kind != VAL_STRING) {
            runtime_error(eval, expr->line, "split() requires two strings");
        } else {
            NovaList* parts = string_split_list(
                target.as.string_val.chars, target.as.string_val.length,
                sep.as.string_val.chars, sep.as.string_val.length);
            if (!parts) {
                runtime_error(eval, expr->line, "Out of memory splitting string");
            } else {
                res = val_list_take(parts);
            }
        }
        nova_free_value(&sep);
        nova_free_value(&target);
        return res;
    }

    /* Built-in: replace(str, old, new) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 7 &&
        strncmp(expr->as.call.callee->as.ident.start, "replace", 7) == 0) {
        if (expr->as.call.arg_count != 3) {
            runtime_error(eval, expr->line, "replace() takes 3 arguments");
            return val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return val_none();
        }
        NovaValue old_v = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&old_v);
            nova_free_value(&target);
            return val_none();
        }
        NovaValue new_v = eval_expr(eval, env, expr->as.call.args[2]);
        if (eval->had_error) {
            nova_free_value(&new_v);
            nova_free_value(&old_v);
            nova_free_value(&target);
            return val_none();
        }

        NovaValue res = val_none();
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

    /* Built-in: join(list, sep) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 4 &&
        strncmp(expr->as.call.callee->as.ident.start, "join", 4) == 0) {
        if (expr->as.call.arg_count != 2) {
            runtime_error(eval, expr->line, "join() takes 2 arguments");
            return val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return val_none();
        }
        NovaValue sep = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&sep);
            nova_free_value(&target);
            return val_none();
        }

        NovaValue res = val_none();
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

    /* Built-in: starts_with(str, prefix) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 11 &&
        strncmp(expr->as.call.callee->as.ident.start, "starts_with", 11) == 0) {
        if (expr->as.call.arg_count != 2) {
            runtime_error(eval, expr->line, "starts_with() takes 2 arguments");
            return val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return val_none();
        }
        NovaValue part = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&part);
            nova_free_value(&target);
            return val_none();
        }

        NovaValue res = val_none();
        if (target.kind != VAL_STRING || part.kind != VAL_STRING) {
            runtime_error(eval, expr->line, "starts_with() requires two strings");
        } else {
            res = val_bool(string_starts_with_bytes(
                target.as.string_val.chars, target.as.string_val.length,
                part.as.string_val.chars, part.as.string_val.length));
        }

        nova_free_value(&part);
        nova_free_value(&target);
        return res;
    }

    /* Built-in: ends_with(str, suffix) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 9 &&
        strncmp(expr->as.call.callee->as.ident.start, "ends_with", 9) == 0) {
        if (expr->as.call.arg_count != 2) {
            runtime_error(eval, expr->line, "ends_with() takes 2 arguments");
            return val_none();
        }
        NovaValue target = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&target);
            return val_none();
        }
        NovaValue part = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&part);
            nova_free_value(&target);
            return val_none();
        }

        NovaValue res = val_none();
        if (target.kind != VAL_STRING || part.kind != VAL_STRING) {
            runtime_error(eval, expr->line, "ends_with() requires two strings");
        } else {
            res = val_bool(string_ends_with_bytes(
                target.as.string_val.chars, target.as.string_val.length,
                part.as.string_val.chars, part.as.string_val.length));
        }

        nova_free_value(&part);
        nova_free_value(&target);
        return res;
    }

    /* Built-in: range(stop) / range(start, stop) / range(start, stop, step) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 5 &&
        strncmp(expr->as.call.callee->as.ident.start, "range", 5) == 0) {
        int argc = expr->as.call.arg_count;
        if (argc < 1 || argc > 3) {
            runtime_error(eval, expr->line, "range() takes 1 to 3 arguments");
            return val_none();
        }

        NovaValue raw_args[3];
        for (int i = 0; i < argc; i++) {
            raw_args[i] = eval_expr(eval, env, expr->as.call.args[i]);
            if (eval->had_error) {
                for (int j = 0; j <= i; j++) {
                    nova_free_value(&raw_args[j]);
                }
                return val_none();
            }
        }

        int invalid_type = 0;
        for (int i = 0; i < argc; i++) {
            if (raw_args[i].kind != VAL_NUMBER) {
                invalid_type = 1;
                break;
            }
        }

        if (invalid_type) {
            for (int i = 0; i < argc; i++) {
                nova_free_value(&raw_args[i]);
            }
            runtime_error(eval, expr->line, "range() arguments must be numbers");
            return val_none();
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

        long start = (long)trunc(start_d);
        long stop = (long)trunc(stop_d);
        long step = (long)trunc(step_d);

        if (step == 0) {
            runtime_error(eval, expr->line, "range() step argument must not be zero");
            return val_none();
        }

        NovaList* list = list_new(8);
        if (!list) {
            runtime_error(eval, expr->line, "Out of memory allocating range list");
            return val_none();
        }

        if (step > 0) {
            for (long cur = start; cur < stop; cur += step) {
                NovaValue item = val_number((double)cur);
                if (!list_append(list, item)) {
                    nova_free_value(&item);
                    list_release(list);
                    runtime_error(eval, expr->line, "Out of memory appending to range list");
                    return val_none();
                }
                nova_free_value(&item);
                if (cur > LONG_MAX - step) break;
            }
        } else {
            for (long cur = start; cur > stop; cur += step) {
                NovaValue item = val_number((double)cur);
                if (!list_append(list, item)) {
                    nova_free_value(&item);
                    list_release(list);
                    runtime_error(eval, expr->line, "Out of memory appending to range list");
                    return val_none();
                }
                nova_free_value(&item);
                if (cur < LONG_MIN - step) break;
            }
        }

        return val_list_take(list);
    }

    /* Built-in: xor(a, b) */
    if (expr->as.call.callee->kind == EXPR_VAR &&
        expr->as.call.callee->as.ident.length == 3 &&
        strncmp(expr->as.call.callee->as.ident.start, "xor", 3) == 0) {
        if (expr->as.call.arg_count != 2) {
            runtime_error(eval, expr->line, "xor() takes exactly 2 arguments");
            return val_none();
        }

        NovaValue a = eval_expr(eval, env, expr->as.call.args[0]);
        if (eval->had_error) {
            nova_free_value(&a);
            return val_none();
        }

        NovaValue b = eval_expr(eval, env, expr->as.call.args[1]);
        if (eval->had_error) {
            nova_free_value(&b);
            nova_free_value(&a);
            return val_none();
        }

        NovaValue res = val_none();
        if (a.kind == VAL_BOOL && b.kind == VAL_BOOL) {
            res = val_bool((a.as.bool_val ? 1 : 0) != (b.as.bool_val ? 1 : 0));
        } else if (a.kind == VAL_NUMBER && b.kind == VAL_NUMBER) {
            long ia = (long)trunc(a.as.number_val);
            long ib = (long)trunc(b.as.number_val);
            res = val_number((double)(ia ^ ib));
        } else {
            runtime_error(eval, expr->line, "xor() requires two booleans or two numbers");
        }

        nova_free_value(&b);
        nova_free_value(&a);
        return res;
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
        case EXPR_LIST: {
            int n = expr->as.list_literal.count;
            NovaList* list = list_new(n > 0 ? n : 4);
            if (!list) {
                runtime_error(eval, expr->line, "Out of memory allocating list");
                return val_none();
            }

            for (int i = 0; i < n; i++) {
                NovaValue elem = eval_expr(eval, env, expr->as.list_literal.items[i]);
                if (eval->had_error) {
                    nova_free_value(&elem);
                    list_release(list);
                    return val_none();
                }
                if (!list_append(list, elem)) {
                    nova_free_value(&elem);
                    list_release(list);
                    runtime_error(eval, expr->line, "Out of memory appending list element");
                    return val_none();
                }
                nova_free_value(&elem);
            }

            return val_list_take(list);
        }
        case EXPR_INDEX: {
            NovaValue target = eval_expr(eval, env, expr->as.index.target);
            if (eval->had_error) {
                nova_free_value(&target);
                return val_none();
            }

            NovaValue idx_val = eval_expr(eval, env, expr->as.index.index);
            if (eval->had_error) {
                nova_free_value(&idx_val);
                nova_free_value(&target);
                return val_none();
            }

            NovaValue result = val_none();
            if (target.kind != VAL_LIST || !target.as.list_val) {
                runtime_error(eval, expr->line, "Index operator requires a list");
            } else if (idx_val.kind != VAL_NUMBER) {
                runtime_error(eval, expr->line, "List index must be a number");
            } else {
                double raw = idx_val.as.number_val;
                long idx = (long)raw;
                if (fabs(raw - (double)idx) >= 1e-12 || idx < 0 || idx >= target.as.list_val->count) {
                    runtime_error(eval, expr->line, "List index out of range");
                } else {
                    result = clone_value(target.as.list_val->items[idx]);
                }
            }

            nova_free_value(&idx_val);
            nova_free_value(&target);
            return result;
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

static NovaExecResult exec_flow(NovaFlowKind flow, NovaValue v) {
    NovaExecResult r;
    r.flow = flow;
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

        case STMT_BREAK:
            return exec_flow(FLOW_BREAK, val_none());

        case STMT_CONTINUE:
            return exec_flow(FLOW_CONTINUE, val_none());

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

        case STMT_INDEX_ASSIGN: {
            NovaValue target = eval_expr(eval, env, stmt->as.index_assign.target);
            if (eval->had_error) {
                nova_free_value(&target);
                return exec_normal(val_none());
            }

            NovaValue idx_val = eval_expr(eval, env, stmt->as.index_assign.index);
            if (eval->had_error) {
                nova_free_value(&idx_val);
                nova_free_value(&target);
                return exec_normal(val_none());
            }

            NovaValue rhs = eval_expr(eval, env, stmt->as.index_assign.value);
            if (eval->had_error) {
                nova_free_value(&rhs);
                nova_free_value(&idx_val);
                nova_free_value(&target);
                return exec_normal(val_none());
            }

            if (target.kind != VAL_LIST || !target.as.list_val || target.as.list_val->ref_count <= 0) {
                runtime_error(eval, stmt->line, "Index assignment requires a list");
            } else if (idx_val.kind != VAL_NUMBER) {
                runtime_error(eval, stmt->line, "List index must be a number");
            } else {
                double raw = idx_val.as.number_val;
                long idx = (long)raw;
                NovaList* list = target.as.list_val;
                if (fabs(raw - (double)idx) >= 1e-12 || idx < 0 || idx >= list->count) {
                    runtime_error(eval, stmt->line, "List index out of range");
                } else if (stmt->as.index_assign.op == TOK_ASSIGN) {
                    NovaValue next_item = clone_value(rhs);
                    nova_free_value(&list->items[idx]);
                    list->items[idx] = next_item;
                } else {
                    NovaValue cur = list->items[idx];
                    if (cur.kind != VAL_NUMBER || rhs.kind != VAL_NUMBER) {
                        runtime_error(eval, stmt->line, "Compound index assignment requires numbers");
                    } else if (stmt->as.index_assign.op == TOK_PLUS_EQ) {
                        NovaValue next_item = val_number(cur.as.number_val + rhs.as.number_val);
                        nova_free_value(&list->items[idx]);
                        list->items[idx] = next_item;
                    } else if (stmt->as.index_assign.op == TOK_MINUS_EQ) {
                        NovaValue next_item = val_number(cur.as.number_val - rhs.as.number_val);
                        nova_free_value(&list->items[idx]);
                        list->items[idx] = next_item;
                    } else {
                        runtime_error(eval, stmt->line, "Unsupported compound index assignment operator");
                    }
                }
            }

            nova_free_value(&rhs);
            nova_free_value(&idx_val);
            nova_free_value(&target);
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
            return exec_normal(val_none());
        }

        case STMT_FOR: {
            NovaValue iter_val = eval_expr(eval, env, stmt->as.for_stmt.iterable);
            if (eval->had_error) {
                nova_free_value(&iter_val);
                return exec_normal(val_none());
            }

            NovaExecResult final_res = exec_normal(val_none());

            if (iter_val.kind == VAL_LIST) {
                NovaList* list = iter_val.as.list_val;
                if (!list || list->ref_count <= 0) {
                    runtime_error(eval, stmt->line, "Invalid list in for loop");
                } else {
                    for (int i = 0; i < list->count; i++) {
                        if (eval->had_error) break;
                        NovaValue elem = clone_value(list->items[i]);
                        env_set_local(env, stmt->as.for_stmt.var_start,
                                      stmt->as.for_stmt.var_length, elem);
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
                for (int i = 0; i < len; i++) {
                    if (eval->had_error) break;
                    NovaValue ch = val_string_n(chars ? (chars + i) : "", 1);
                    env_set_local(env, stmt->as.for_stmt.var_start,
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
                runtime_error(eval, stmt->line, "for loop requires a list or string");
            }

            nova_free_value(&iter_val);
            return final_res;
        }

        case STMT_FUNC_DEF: {
            NovaValue fn = val_func(stmt, env);
            env_set_local(env, stmt->as.func_def.name_start, stmt->as.func_def.name_length, fn);
            nova_free_value(&fn);
            return exec_normal(val_none());
        }

        case STMT_BLOCK: {
            for (int i = 0; i < stmt->as.block.count; i++) {
                if (eval->had_error) break;
                NovaExecResult r = exec_stmt(eval, env, stmt->as.block.items[i]);
                if (r.flow != FLOW_NORMAL) {
                    return r;
                }
                nova_free_value(&r.value);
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
    if (eval->globals) {
        env_clear_entries(eval->globals);
        env_release(eval->globals);
        eval->globals = NULL;
    }
    eval->user_data = NULL;
}

NovaValue nova_eval_program(NovaEvaluator* eval, const NovaProgram* program) {
    NovaValue last = val_none();
    if (!eval || !program) return last;
    for (int i = 0; i < program->count; i++) {
        if (eval->had_error) break;
        NovaExecResult r = exec_stmt(eval, eval->globals, program->statements[i]);
        nova_free_value(&last);
        if (r.flow == FLOW_BREAK || r.flow == FLOW_CONTINUE) {
            nova_free_value(&r.value);
            runtime_error(eval, program->statements[i]->line,
                          "Loop control statement used outside of a loop");
            last = val_none();
            break;
        }
        last = r.value;
        if (r.flow == FLOW_RETURN) {
            break;
        }
    }
    return last;
}