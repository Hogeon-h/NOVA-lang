/* NOVA 표준 라이브러리: 네이티브 함수로 전역에 등록된다 (스크립트에서 같은 이름을 만들면 가려짐)
   - dict: keys · values · items · get · merge
   - 수학: sqrt sin cos tan asin acos atan atan2 exp log log10 pow hypot clamp lerp sign deg rad, pi · e · inf
   - 난수 (시드 고정, 리플레이 · 멀티플레이에서 같은 결과): random randint uniform choice shuffled seed
   - 목록: map filter any all zip enumerate */
#include "eval.h"
#include "mem.h"
#include "nova_host.h"
#include "nstr.h"
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#ifndef M_E
#define M_E 2.71828182845904523536
#endif

char* nova_value_to_text(NovaValue v, int quoted, int* out_len);
char* nova_format_value(NovaValue v, const char* spec, int* out_len);
int nova_values_equal(NovaValue a, NovaValue b);
int nova_is_truthy(NovaValue v);

static NovaValue fail(NovaEvaluator* eval, const char* msg) {
    nova_raise(eval, msg);
    return nova_val_none();
}

static int want_args(NovaEvaluator* eval, int argc, int lo, int hi, const char* msg) {
    if (argc < lo || argc > hi) {
        nova_raise(eval, msg);
        return 0;
    }
    return 1;
}

static int num_arg(NovaEvaluator* eval, const NovaValue* argv, int i, double* out, const char* msg) {
    if (argv[i].kind != VAL_NUMBER) {
        nova_raise(eval, msg);
        return 0;
    }
    *out = argv[i].as.number_val;
    return 1;
}

/* ---------------- dict ---------------- */

static NovaValue dict_list(NovaEvaluator* eval, int argc, const NovaValue* argv, int which, const char* name) {
    char msg[64];
    snprintf(msg, sizeof msg, "%s() requires a dict", name);
    if (argc != 1 || argv[0].kind != VAL_DICT || !argv[0].as.dict_val) return fail(eval, msg);
    NovaDict* d = argv[0].as.dict_val;
    NovaList* out = nova_list_new(d->count > 0 ? d->count : 1);
    if (!out) return fail(eval, "Out of memory");
    for (int i = 0; i < d->count; i++) {
        if (which == 0) {
            nova_list_append(out, d->keys[i]);
        } else if (which == 1) {
            nova_list_append(out, d->values[i]);
        } else {
            NovaList* pair = nova_list_new(2);
            if (!pair) break;
            nova_list_append(pair, d->keys[i]);
            nova_list_append(pair, d->values[i]);
            NovaValue pv = nova_val_list_take(pair);
            nova_list_append(out, pv);
            nova_free_value(&pv);
        }
    }
    return nova_val_list_take(out);
}

static NovaValue n_keys(NovaEvaluator* e, int c, const NovaValue* a, void* u) { (void)u; return dict_list(e, c, a, 0, "keys"); }
static NovaValue n_values(NovaEvaluator* e, int c, const NovaValue* a, void* u) { (void)u; return dict_list(e, c, a, 1, "values"); }
static NovaValue n_items(NovaEvaluator* e, int c, const NovaValue* a, void* u) { (void)u; return dict_list(e, c, a, 2, "items"); }

/* get(dict, key[, 기본값]) · get(list, i[, 기본값]) */
static NovaValue n_get(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) {
    (void)u;
    if (!want_args(eval, argc, 2, 3, "get() takes 2 or 3 arguments")) return nova_val_none();
    NovaValue dflt = argc == 3 ? argv[2] : nova_val_none();
    if (argv[0].kind == VAL_DICT && argv[0].as.dict_val) {
        NovaValue* hit = nova_dict_get(argv[0].as.dict_val, argv[1]);
        return nova_clone_value(hit ? *hit : dflt);
    }
    if (argv[0].kind == VAL_LIST && argv[0].as.list_val && argv[1].kind == VAL_NUMBER) {
        NovaList* l = argv[0].as.list_val;
        double i = trunc(argv[1].as.number_val);
        if (i < 0) i += l->count;
        if (i >= 0 && i < l->count) return nova_clone_value(l->items[(int)i]);
        return nova_clone_value(dflt);
    }
    return fail(eval, "get() requires a dict or list");
}

/* merge(a, b): a 에 b 를 덮어쓴 새 dict */
static NovaValue n_merge(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) {
    (void)u;
    if (argc < 1) return fail(eval, "merge() requires dicts");
    NovaDict* out = nova_dict_new();
    if (!out) return fail(eval, "Out of memory");
    for (int k = 0; k < argc; k++) {
        if (argv[k].kind != VAL_DICT || !argv[k].as.dict_val) {
            nova_dict_release(out);
            return fail(eval, "merge() requires dicts");
        }
        NovaDict* d = argv[k].as.dict_val;
        for (int i = 0; i < d->count; i++) nova_dict_set(out, d->keys[i], d->values[i]);
    }
    return nova_val_dict_take(out);
}

/* ---------------- 수학 ---------------- */

#define MATH1(fname, expr_)                                                                  \
    static NovaValue n_##fname(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) { \
        (void)u;                                                                             \
        double x;                                                                            \
        if (argc != 1 || !num_arg(eval, argv, 0, &x, #fname "() requires a number"))         \
            return argc != 1 ? fail(eval, #fname "() takes 1 argument") : nova_val_none();   \
        return nova_val_number(expr_);                                                       \
    }

MATH1(sin, sin(x))
MATH1(cos, cos(x))
MATH1(tan, tan(x))
MATH1(asin, asin(x))
MATH1(acos, acos(x))
MATH1(atan, atan(x))
MATH1(exp, exp(x))
MATH1(log10, log10(x))
MATH1(sign, (x > 0) - (x < 0))
MATH1(deg, x * 180.0 / M_PI)
MATH1(rad, x * M_PI / 180.0)

static NovaValue n_sqrt(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) {
    (void)u;
    double x;
    if (argc != 1) return fail(eval, "sqrt() takes 1 argument");
    if (!num_arg(eval, argv, 0, &x, "sqrt() requires a number")) return nova_val_none();
    if (x < 0) return fail(eval, "sqrt() of a negative number");
    return nova_val_number(sqrt(x));
}

static NovaValue n_log(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) {
    (void)u;
    double x, b = M_E;
    if (!want_args(eval, argc, 1, 2, "log() takes 1 or 2 arguments")) return nova_val_none();
    if (!num_arg(eval, argv, 0, &x, "log() requires numbers")) return nova_val_none();
    if (argc == 2 && !num_arg(eval, argv, 1, &b, "log() requires numbers")) return nova_val_none();
    if (x <= 0 || b <= 0 || b == 1) return fail(eval, "log() of a non-positive number or bad base");
    return nova_val_number(argc == 2 ? log(x) / log(b) : log(x));
}

#define MATH2(fname, expr_)                                                                  \
    static NovaValue n_##fname(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) { \
        (void)u;                                                                             \
        double a, b;                                                                         \
        if (argc != 2) return fail(eval, #fname "() takes 2 arguments");                     \
        if (!num_arg(eval, argv, 0, &a, #fname "() requires numbers") ||                     \
            !num_arg(eval, argv, 1, &b, #fname "() requires numbers"))                       \
            return nova_val_none();                                                          \
        return nova_val_number(expr_);                                                       \
    }

MATH2(atan2, atan2(a, b))
MATH2(pow, pow(a, b))
MATH2(hypot, hypot(a, b))

static NovaValue n_clamp(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) {
    (void)u;
    double x, lo, hi;
    if (argc != 3) return fail(eval, "clamp(x, lo, hi) takes 3 arguments");
    if (!num_arg(eval, argv, 0, &x, "clamp() requires numbers") || !num_arg(eval, argv, 1, &lo, "clamp() requires numbers") ||
        !num_arg(eval, argv, 2, &hi, "clamp() requires numbers"))
        return nova_val_none();
    return nova_val_number(x < lo ? lo : x > hi ? hi : x);
}

static NovaValue n_lerp(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) {
    (void)u;
    double a, b, t;
    if (argc != 3) return fail(eval, "lerp(a, b, t) takes 3 arguments");
    if (!num_arg(eval, argv, 0, &a, "lerp() requires numbers") || !num_arg(eval, argv, 1, &b, "lerp() requires numbers") ||
        !num_arg(eval, argv, 2, &t, "lerp() requires numbers"))
        return nova_val_none();
    return nova_val_number(a + (b - a) * t);
}

/* ---------------- 난수 (xorshift64*, 평가기마다 상태) ---------------- */

static unsigned long long rng_next(NovaEvaluator* eval) {
    unsigned long long x = eval->rng_state ? eval->rng_state : 0x9E3779B97F4A7C15ULL;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    eval->rng_state = x;
    return x * 0x2545F4914F6CDD1DULL;
}

static double rng_unit(NovaEvaluator* eval) { /* [0, 1) */
    return (double)(rng_next(eval) >> 11) * (1.0 / 9007199254740992.0);
}

static NovaValue n_random(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) {
    (void)u;
    (void)argv;
    if (argc != 0) return fail(eval, "random() takes no arguments");
    return nova_val_number(rng_unit(eval));
}

static NovaValue n_uniform(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) {
    (void)u;
    double a, b;
    if (argc != 2) return fail(eval, "uniform(a, b) takes 2 arguments");
    if (!num_arg(eval, argv, 0, &a, "uniform() requires numbers") || !num_arg(eval, argv, 1, &b, "uniform() requires numbers"))
        return nova_val_none();
    return nova_val_number(a + (b - a) * rng_unit(eval));
}

static NovaValue n_randint(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) {
    (void)u;
    double a, b;
    if (argc != 2) return fail(eval, "randint(a, b) takes 2 arguments");
    if (!num_arg(eval, argv, 0, &a, "randint() requires numbers") || !num_arg(eval, argv, 1, &b, "randint() requires numbers"))
        return nova_val_none();
    a = ceil(a);
    b = floor(b);
    if (b < a) return fail(eval, "randint(a, b) needs a <= b");
    double span = b - a + 1;
    return nova_val_number(a + floor(rng_unit(eval) * span));
}

static NovaValue n_choice(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) {
    (void)u;
    if (argc != 1 || argv[0].kind != VAL_LIST || !argv[0].as.list_val) return fail(eval, "choice() requires a list");
    NovaList* l = argv[0].as.list_val;
    if (l->count == 0) return fail(eval, "choice() from an empty list");
    int i = (int)floor(rng_unit(eval) * l->count);
    if (i >= l->count) i = l->count - 1;
    return nova_clone_value(l->items[i]);
}

static NovaValue n_shuffled(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) {
    (void)u;
    if (argc != 1 || argv[0].kind != VAL_LIST || !argv[0].as.list_val) return fail(eval, "shuffled() requires a list");
    NovaList* src = argv[0].as.list_val;
    NovaList* l = nova_list_new(src->count > 0 ? src->count : 1);
    if (!l) return fail(eval, "Out of memory");
    for (int i = 0; i < src->count; i++) nova_list_append(l, src->items[i]);
    for (int i = l->count - 1; i > 0; i--) {
        int j = (int)floor(rng_unit(eval) * (i + 1));
        if (j > i) j = i;
        NovaValue t = l->items[i];
        l->items[i] = l->items[j];
        l->items[j] = t;
    }
    return nova_val_list_take(l);
}

static NovaValue n_seed(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) {
    (void)u;
    double s;
    if (argc != 1 || !num_arg(eval, argv, 0, &s, "seed() requires a number")) return nova_val_none();
    /* 범위 밖 실수를 정수로 바꾸면 정의되지 않은 동작이라 끝값으로 자른다 */
    long long si = s != s ? 0 : s >= 9223372036854775807.0 ? LLONG_MAX : s <= -9223372036854775808.0 ? LLONG_MIN : (long long)s;
    nova_host_set_seed(eval, (unsigned long long)si);
    return nova_val_none();
}

/* ---------------- 목록 ---------------- */

static int list_arg(NovaEvaluator* eval, NovaValue v, NovaList** out, const char* msg) {
    if (v.kind != VAL_LIST || !v.as.list_val) {
        nova_raise(eval, msg);
        return 0;
    }
    *out = v.as.list_val;
    return 1;
}

static int is_callable(NovaValue v) {
    return v.kind == VAL_FUNC || v.kind == VAL_NATIVE_FUNC || v.kind == VAL_BOUND_METHOD || v.kind == VAL_CLASS;
}

static NovaValue map_filter(NovaEvaluator* eval, int argc, const NovaValue* argv, int is_filter) {
    const char* msg = is_filter ? "filter(f, list) takes a function and a list" : "map(f, list) takes a function and a list";
    NovaList* src;
    if (argc != 2 || !is_callable(argv[0])) return fail(eval, msg);
    if (!list_arg(eval, argv[1], &src, msg)) return nova_val_none();
    /* f 안에서 원본이 바뀌어도 안전하게 붙잡아 둔다 */
    nova_list_retain(src);
    NovaList* out = nova_list_new(src->count > 0 ? src->count : 1);
    for (int i = 0; out && i < src->count && !eval->had_error; i++) {
        NovaValue r = nova_call_value(eval, argv[0], 1, &src->items[i], eval->current_line);
        if (eval->had_error) {
            nova_free_value(&r);
            break;
        }
        if (!is_filter) nova_list_append(out, r);
        else if (nova_is_truthy(r)) nova_list_append(out, src->items[i]);
        nova_free_value(&r);
    }
    nova_list_release(src);
    if (!out) return fail(eval, "Out of memory");
    if (eval->had_error) {
        nova_list_release(out);
        return nova_val_none();
    }
    return nova_val_list_take(out);
}

static NovaValue n_map(NovaEvaluator* e, int c, const NovaValue* a, void* u) { (void)u; return map_filter(e, c, a, 0); }
static NovaValue n_filter(NovaEvaluator* e, int c, const NovaValue* a, void* u) { (void)u; return map_filter(e, c, a, 1); }

static NovaValue any_all(NovaEvaluator* eval, int argc, const NovaValue* argv, int is_all) {
    NovaList* l;
    if (argc != 1) return fail(eval, is_all ? "all() takes 1 list" : "any() takes 1 list");
    if (!list_arg(eval, argv[0], &l, is_all ? "all() requires a list" : "any() requires a list")) return nova_val_none();
    for (int i = 0; i < l->count; i++) {
        int t = nova_is_truthy(l->items[i]);
        if (is_all && !t) return nova_val_bool(0);
        if (!is_all && t) return nova_val_bool(1);
    }
    return nova_val_bool(is_all);
}

static NovaValue n_any(NovaEvaluator* e, int c, const NovaValue* a, void* u) { (void)u; return any_all(e, c, a, 0); }
static NovaValue n_all(NovaEvaluator* e, int c, const NovaValue* a, void* u) { (void)u; return any_all(e, c, a, 1); }

static int list_contains_value(const NovaList* list, NovaValue value) {
    for (int i = 0; list && i < list->count; i++) {
        if (nova_values_equal(list->items[i], value)) return 1;
    }
    return 0;
}

static int list_append_unique(NovaList* list, NovaValue value) {
    return list_contains_value(list, value) || nova_list_append(list, value);
}

typedef struct {
    const NovaList* list;
    int next_index;
} NovaFlattenFrame;

static NovaValue n_flatten(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) {
    (void)u;
    NovaList* root;
    if (argc != 1 || !list_arg(eval, argv[0], &root, "flatten() requires one list")) {
        if (argc != 1) return fail(eval, "flatten() takes 1 list");
        return nova_val_none();
    }

    NovaList* out = nova_list_new(root->count);
    NovaFlattenFrame* frames = (NovaFlattenFrame*)malloc(sizeof(NovaFlattenFrame) * 8);
    if (!out || !frames) {
        nova_list_release(out);
        free(frames);
        return fail(eval, "Out of memory");
    }
    int depth = 1;
    int capacity = 8;
    frames[0] = (NovaFlattenFrame){root, 0};

    while (depth > 0) {
        NovaFlattenFrame* frame = &frames[depth - 1];
        if (frame->next_index >= frame->list->count) {
            depth--;
            continue;
        }
        NovaValue item = frame->list->items[frame->next_index++];
        if (item.kind == VAL_LIST && item.as.list_val) {
            int cyclic = 0;
            for (int i = 0; i < depth; i++) {
                if (frames[i].list == item.as.list_val) {
                    cyclic = 1;
                    break;
                }
            }
            if (cyclic) {
                free(frames);
                nova_list_release(out);
                return fail(eval, "flatten() cannot process a cyclic list");
            }
            if (depth == capacity) {
                if (capacity > INT_MAX / 2) {
                    free(frames);
                    nova_list_release(out);
                    return fail(eval, "flatten() nesting is too deep");
                }
                int next_capacity = capacity * 2;
                NovaFlattenFrame* next = (NovaFlattenFrame*)realloc(
                    frames, sizeof(NovaFlattenFrame) * (size_t)next_capacity);
                if (!next) {
                    free(frames);
                    nova_list_release(out);
                    return fail(eval, "Out of memory");
                }
                frames = next;
                capacity = next_capacity;
            }
            frames[depth++] = (NovaFlattenFrame){item.as.list_val, 0};
        } else if (!nova_list_append(out, item)) {
            free(frames);
            nova_list_release(out);
            return fail(eval, "Out of memory");
        }
    }

    free(frames);
    return nova_val_list_take(out);
}

static NovaValue n_chunk(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) {
    (void)u;
    NovaList* src;
    double raw_size;
    if (argc != 2) return fail(eval, "chunk(list, size) takes 2 arguments");
    if (!list_arg(eval, argv[0], &src, "chunk() requires a list") ||
        !num_arg(eval, argv, 1, &raw_size, "chunk() size must be a positive integer")) {
        return nova_val_none();
    }
    if (!isfinite(raw_size) || raw_size < 1 || raw_size > INT_MAX ||
        trunc(raw_size) != raw_size) {
        return fail(eval, "chunk() size must be a positive integer");
    }
    int size = (int)raw_size;
    int chunk_count = src->count / size + (src->count % size != 0);
    NovaList* out = nova_list_new(chunk_count > 0 ? chunk_count : 1);
    if (!out) return fail(eval, "Out of memory");

    for (int start = 0; start < src->count; start += size) {
        int length = src->count - start < size ? src->count - start : size;
        NovaList* part = nova_list_new(length);
        if (!part) {
            nova_list_release(out);
            return fail(eval, "Out of memory");
        }
        for (int i = 0; i < length; i++) {
            if (!nova_list_append(part, src->items[start + i])) {
                nova_list_release(part);
                nova_list_release(out);
                return fail(eval, "Out of memory");
            }
        }
        NovaValue part_value = nova_val_list_take(part);
        if (!nova_list_append(out, part_value)) {
            nova_free_value(&part_value);
            nova_list_release(out);
            return fail(eval, "Out of memory");
        }
        nova_free_value(&part_value);
    }

    return nova_val_list_take(out);
}

static NovaValue n_set_operation(NovaEvaluator* eval, int argc, const NovaValue* argv,
                                 int operation) {
    if (argc < 1) return fail(eval, "set operations require at least one list");
    NovaList** inputs = (NovaList**)calloc((size_t)argc, sizeof(NovaList*));
    if (!inputs) return fail(eval, "Out of memory");
    for (int i = 0; i < argc; i++) {
        if (!list_arg(eval, argv[i], &inputs[i], "set operations require lists")) {
            free(inputs);
            return nova_val_none();
        }
    }

    NovaList* out = nova_list_new(inputs[0]->count);
    if (!out) {
        free(inputs);
        return fail(eval, "Out of memory");
    }
    if (operation == 0) {
        for (int i = 0; i < argc; i++) {
            for (int j = 0; j < inputs[i]->count; j++) {
                if (!list_append_unique(out, inputs[i]->items[j])) {
                    free(inputs);
                    nova_list_release(out);
                    return fail(eval, "Out of memory");
                }
            }
        }
    } else {
        for (int i = 0; i < inputs[0]->count; i++) {
            NovaValue value = inputs[0]->items[i];
            int keep = 1;
            for (int j = 1; j < argc; j++) {
                int found = list_contains_value(inputs[j], value);
                if ((operation == 1 && !found) || (operation == 2 && found)) {
                    keep = 0;
                    break;
                }
            }
            if (keep && !list_append_unique(out, value)) {
                free(inputs);
                nova_list_release(out);
                return fail(eval, "Out of memory");
            }
        }
    }

    free(inputs);
    return nova_val_list_take(out);
}

static NovaValue n_set_union(NovaEvaluator* e, int c, const NovaValue* a, void* u) {
    (void)u; return n_set_operation(e, c, a, 0);
}
static NovaValue n_set_intersection(NovaEvaluator* e, int c, const NovaValue* a, void* u) {
    (void)u; return n_set_operation(e, c, a, 1);
}
static NovaValue n_set_difference(NovaEvaluator* e, int c, const NovaValue* a, void* u) {
    (void)u; return n_set_operation(e, c, a, 2);
}

static NovaValue make_pair(NovaValue a, NovaValue b) {
    NovaList* p = nova_list_new(2);
    if (!p) return nova_val_none();
    nova_list_append(p, a);
    nova_list_append(p, b);
    return nova_val_list_take(p);
}

/* zip(a, b, ...): row lists up to the shortest input */
static NovaValue n_zip(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) {
    (void)u;
    if (argc < 2) return fail(eval, "zip() takes at least 2 lists");
    NovaList** inputs = (NovaList**)calloc((size_t)argc, sizeof(NovaList*));
    if (!inputs) return fail(eval, "Out of memory");
    int n = INT_MAX;
    for (int i = 0; i < argc; i++) {
        if (!list_arg(eval, argv[i], &inputs[i], "zip() requires lists")) {
            free(inputs);
            return nova_val_none();
        }
        if (inputs[i]->count < n) n = inputs[i]->count;
    }
    NovaList* out = nova_list_new(n > 0 ? n : 1);
    if (!out) {
        free(inputs);
        return fail(eval, "Out of memory");
    }
    for (int i = 0; i < n; i++) {
        NovaList* row = nova_list_new(argc);
        if (!row) {
            free(inputs);
            nova_list_release(out);
            return fail(eval, "Out of memory");
        }
        for (int j = 0; j < argc; j++) {
            if (!nova_list_append(row, inputs[j]->items[i])) {
                nova_list_release(row);
                free(inputs);
                nova_list_release(out);
                return fail(eval, "Out of memory");
            }
        }
        NovaValue row_value = nova_val_list_take(row);
        if (!nova_list_append(out, row_value)) {
            nova_free_value(&row_value);
            free(inputs);
            nova_list_release(out);
            return fail(eval, "Out of memory");
        }
        nova_free_value(&row_value);
    }
    free(inputs);
    return nova_val_list_take(out);
}

/* enumerate(list[, start]): [[index, item], ...] */
static NovaValue n_enumerate(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) {
    (void)u;
    NovaList* l;
    double start = 0;
    if (!want_args(eval, argc, 1, 2, "enumerate() takes a list and an optional start")) return nova_val_none();
    if (argc == 2 && !num_arg(eval, argv, 1, &start, "enumerate() start must be a number")) return nova_val_none();
    l = nova_value_as_list(argv[0]);
    if (!l) return fail(eval, "enumerate() requires a list, string or dict");
    NovaList* out = nova_list_new(l->count > 0 ? l->count : 1);
    if (!out) {
        nova_list_release(l);
        return fail(eval, "Out of memory");
    }
    for (int i = 0; i < l->count; i++) {
        NovaValue p = make_pair(nova_val_number(start + i), l->items[i]);
        nova_list_append(out, p);
        nova_free_value(&p);
    }
    nova_list_release(l);
    return nova_val_list_take(out);
}

/* list(x): 목록으로 (문자열은 글자, dict 는 키) · reversed(x): 뒤집은 새 목록 · copy(x): 복사본 */
static NovaValue n_list(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) {
    (void)u;
    if (!want_args(eval, argc, 0, 1, "list() takes at most 1 argument")) return nova_val_none();
    NovaList* l = argc == 0 ? nova_list_new(1) : nova_value_as_list(argv[0]);
    return l ? nova_val_list_take(l) : fail(eval, "list() requires a list, string or dict");
}

static NovaValue n_reversed(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) {
    (void)u;
    if (!want_args(eval, argc, 1, 1, "reversed() takes 1 argument")) return nova_val_none();
    NovaList* l = nova_value_as_list(argv[0]);
    if (!l) return fail(eval, "reversed() requires a list, string or dict");
    NovaList* out = nova_list_new(l->count > 0 ? l->count : 1);
    for (int i = l->count - 1; out && i >= 0; i--) nova_list_append(out, l->items[i]);
    nova_list_release(l);
    return out ? nova_val_list_take(out) : fail(eval, "Out of memory");
}

static NovaValue n_copy(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) {
    (void)u;
    if (!want_args(eval, argc, 1, 1, "copy() takes 1 argument")) return nova_val_none();
    if (argv[0].kind == VAL_INSTANCE) return fail(eval, "copy() works on lists, dicts and plain values, not objects");
    return nova_clone_value(argv[0]); /* 리스트 · dict 는 고칠 때 갈라진다 (CoW) */
}

/* int(x): 소수점 아래를 버린다 (숫자 · 숫자로 된 글 · True/False) */
static NovaValue n_int(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) {
    (void)u;
    if (!want_args(eval, argc, 1, 1, "int() takes 1 argument")) return nova_val_none();
    double d = 0;
    if (argv[0].kind == VAL_NUMBER) {
        d = argv[0].as.number_val;
    } else if (argv[0].kind == VAL_BOOL) {
        d = nova_is_truthy(argv[0]) ? 1 : 0;
    } else if (argv[0].kind == VAL_STRING) {
        const char* s = argv[0].as.string_val.chars ? argv[0].as.string_val.chars : "";
        char* tail = NULL;
        d = strtod(s, &tail);
        while (*tail == ' ' || *tail == '\t' || *tail == '\n' || *tail == '\r') tail++;
        if (tail == s || *tail || tail != s + argv[0].as.string_val.length) return fail(eval, "int() invalid numeric string");
    } else {
        return fail(eval, "int() requires a number or a string");
    }
    if (!isfinite(d)) return fail(eval, "int() cannot convert infinity or NaN");
    d = trunc(d);
    return nova_val_number(d == 0 ? 0 : d); /* -0 → 0 */
}

static NovaValue n_bool(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) {
    (void)u;
    if (!want_args(eval, argc, 1, 1, "bool() takes 1 argument")) return nova_val_none();
    return nova_val_bool(nova_is_truthy(argv[0]));
}

/* ord("가") = 44032 · chr(44032) = "가" */
static NovaValue n_ord(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) {
    (void)u;
    if (argc != 1 || argv[0].kind != VAL_STRING) return fail(eval, "ord() takes a one-character string");
    const unsigned char* s = (const unsigned char*)argv[0].as.string_val.chars;
    int len = argv[0].as.string_val.length;
    if (len <= 0 || nova_utf8_char_len((const char*)s, len, 0) != len) return fail(eval, "ord() takes a one-character string");
    long cp = len == 1 ? s[0] : len == 2 ? (s[0] & 0x1F) : len == 3 ? (s[0] & 0x0F) : (s[0] & 0x07);
    for (int i = 1; i < len; i++) cp = (cp << 6) | (s[i] & 0x3F);
    return nova_val_number((double)cp);
}

static NovaValue n_chr(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) {
    (void)u;
    double d;
    if (!want_args(eval, argc, 1, 1, "chr() takes 1 argument")) return nova_val_none();
    if (!num_arg(eval, argv, 0, &d, "chr() requires a number")) return nova_val_none();
    if (!(d >= 1 && d <= 0x10FFFF) || d != floor(d) || (d >= 0xD800 && d <= 0xDFFF)) {
        return fail(eval, "chr() needs a character code from 1 to 1114111");
    }
    unsigned long c = (unsigned long)d;
    char b[4];
    int n = 0;
    if (c < 0x80) {
        b[n++] = (char)c;
    } else if (c < 0x800) {
        b[n++] = (char)(0xC0 | (c >> 6));
        b[n++] = (char)(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        b[n++] = (char)(0xE0 | (c >> 12));
        b[n++] = (char)(0x80 | ((c >> 6) & 0x3F));
        b[n++] = (char)(0x80 | (c & 0x3F));
    } else {
        b[n++] = (char)(0xF0 | (c >> 18));
        b[n++] = (char)(0x80 | ((c >> 12) & 0x3F));
        b[n++] = (char)(0x80 | ((c >> 6) & 0x3F));
        b[n++] = (char)(0x80 | (c & 0x3F));
    }
    return nova_val_string_n(b, n);
}

/* format(값, "형식"): f-string 의 {값:형식} 과 같음 */
static NovaValue n_format(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) {
    (void)u;
    if (argc != 2 || argv[1].kind != VAL_STRING) return fail(eval, "format(value, spec) takes a value and a spec string");
    char spec[128];
    int n = argv[1].as.string_val.length < 127 ? argv[1].as.string_val.length : 127;
    memcpy(spec, argv[1].as.string_val.chars, (size_t)n);
    spec[n] = '\0';
    int len = 0;
    char* t = nova_format_value(argv[0], spec, &len);
    if (!t) return fail(eval, "Bad format spec");
    NovaValue r = nova_val_string_n(t, len);
    free(t);
    return r;
}

/* isinstance(값, 클래스): 그 클래스나 자식 클래스의 객체인지 */
static NovaValue n_isinstance(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) {
    (void)u;
    if (argc != 2 || argv[1].kind != VAL_CLASS) return fail(eval, "isinstance(value, Class) takes a value and a class");
    if (argv[0].kind != VAL_INSTANCE || !argv[0].as.instance_val) return nova_val_bool(0);
    for (const NovaClass* c = argv[0].as.instance_val->klass; c; c = c->base) {
        if (c == argv[1].as.class_val) return nova_val_bool(1);
    }
    return nova_val_bool(0);
}

static NovaValue n_error_type(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) {
    (void)argv;
    (void)u;
    if (argc != 0) return fail(eval, "error_type() takes no arguments");
    if (!eval->last_error_type) return nova_val_none();
    return nova_val_string_n(eval->last_error_type, (int)strlen(eval->last_error_type));
}

static NovaValue n_error_code(NovaEvaluator* eval, int argc, const NovaValue* argv, void* u) {
    (void)argv;
    (void)u;
    if (argc != 0) return fail(eval, "error_code() takes no arguments");
    if (!eval->last_error_type) return nova_val_none();
    return nova_val_number((double)eval->last_error_code);
}

/* ---------------- 등록 ---------------- */

void nova_host_set_seed(NovaEvaluator* eval, unsigned long long seed) {
    if (!eval) return;
    /* splitmix64 로 섞어서 0 이 안 되게 */
    unsigned long long z = seed + 0x9E3779B97F4A7C15ULL;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    z ^= z >> 31;
    eval->rng_state = z ? z : 0x9E3779B97F4A7C15ULL;
}

void nova_stdlib_register(NovaEvaluator* eval) {
    static const struct { const char* name; NovaNativeFn fn; } fns[] = {
        {"keys", n_keys}, {"values", n_values}, {"items", n_items}, {"get", n_get}, {"merge", n_merge},
        {"sqrt", n_sqrt}, {"sin", n_sin}, {"cos", n_cos}, {"tan", n_tan}, {"asin", n_asin}, {"acos", n_acos},
        {"atan", n_atan}, {"atan2", n_atan2}, {"exp", n_exp}, {"log", n_log}, {"log10", n_log10},
        {"pow", n_pow}, {"hypot", n_hypot}, {"clamp", n_clamp}, {"lerp", n_lerp}, {"sign", n_sign},
        {"deg", n_deg}, {"rad", n_rad},
        {"random", n_random}, {"uniform", n_uniform}, {"randint", n_randint}, {"choice", n_choice},
        {"shuffled", n_shuffled}, {"seed", n_seed},
        {"map", n_map}, {"filter", n_filter}, {"any", n_any}, {"all", n_all},
        {"flatten", n_flatten}, {"chunk", n_chunk}, {"zip", n_zip},
        {"set_union", n_set_union}, {"set_intersection", n_set_intersection},
        {"set_difference", n_set_difference},
        {"list", n_list}, {"reversed", n_reversed}, {"copy", n_copy}, {"int", n_int}, {"bool", n_bool},
        {"ord", n_ord}, {"chr", n_chr},
        {"enumerate", n_enumerate}, {"format", n_format}, {"isinstance", n_isinstance},
        {"error_type", n_error_type}, {"error_code", n_error_code},
    };
    for (size_t i = 0; i < sizeof fns / sizeof fns[0]; i++) nova_host_register_fn(eval, fns[i].name, fns[i].fn);
    nova_host_set_number(eval, "pi", M_PI);
    nova_host_set_number(eval, "e", M_E);
    nova_host_set_number(eval, "inf", INFINITY);
}
