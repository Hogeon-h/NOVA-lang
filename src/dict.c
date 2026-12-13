/* NOVA dict: 넣은 순서를 지키는 해시 테이블 (Python dict 처럼)
   리스트처럼 참조 카운트 + 고칠 때 복사(CoW) */
#include "mem.h"
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int nova_dict_key_ok(NovaValue k) {
    return k.kind == VAL_STRING || k.kind == VAL_NUMBER || k.kind == VAL_BOOL || k.kind == VAL_NONE;
}

static uint32_t hash_key(NovaValue k) {
    uint32_t h = 2166136261u;
    if (k.kind == VAL_STRING) {
        for (int i = 0; i < k.as.string_val.length; i++) {
            h ^= (unsigned char)k.as.string_val.chars[i];
            h *= 16777619u;
        }
        return h;
    }
    if (k.kind == VAL_NUMBER) {
        double d = k.as.number_val;
        if (d == 0.0) d = 0.0; /* -0 == 0 */
        uint64_t bits;
        memcpy(&bits, &d, sizeof bits);
        bits ^= bits >> 33;
        bits *= 0xff51afd7ed558ccdULL;
        bits ^= bits >> 33;
        return (uint32_t)bits ^ 0x9e3779b9u;
    }
    if (k.kind == VAL_BOOL) return k.as.bool_val ? 0x51ed2701u : 0x2545f491u;
    return 0x7f4a7c15u; /* None */
}

static int keys_equal(NovaValue a, NovaValue b) {
    if (a.kind != b.kind) return 0;
    switch (a.kind) {
        case VAL_STRING:
            return a.as.string_val.length == b.as.string_val.length &&
                   (a.as.string_val.length == 0 ||
                    memcmp(a.as.string_val.chars, b.as.string_val.chars, (size_t)a.as.string_val.length) == 0);
        case VAL_NUMBER: return a.as.number_val == b.as.number_val;
        case VAL_BOOL: return (!!a.as.bool_val) == (!!b.as.bool_val);
        case VAL_NONE: return 1;
        default: return 0;
    }
}

NovaDict* nova_dict_new(void) {
    NovaDict* d = (NovaDict*)calloc(1, sizeof(NovaDict));
    if (!d) return NULL;
    d->ref_count = 1;
    return d;
}

NovaDict* nova_dict_retain(NovaDict* d) {
    if (!d || d->ref_count <= 0) return NULL;
    d->ref_count++;
    return d;
}

static void dict_clear_items(NovaDict* d) {
    for (int i = 0; i < d->count; i++) {
        nova_free_value(&d->keys[i]);
        nova_free_value(&d->values[i]);
    }
    d->count = 0;
    if (d->index) {
        for (int i = 0; i < d->index_cap; i++) d->index[i] = -1;
    }
}

void nova_dict_release(NovaDict* d) {
    if (!d || d->ref_count <= 0) return;
    d->ref_count--;
    if (d->ref_count > 0) return;
    dict_clear_items(d);
    free(d->keys);
    free(d->values);
    free(d->index);
    free(d);
}

void nova_dict_clear(NovaDict* d) {
    if (d) dict_clear_items(d);
}

/* index 를 다시 만든다 (count 의 2 배 이상, 2 의 거듭제곱) */
static int rebuild_index(NovaDict* d, int min_cap) {
    int cap = 8;
    while (cap < min_cap * 2) {
        if (cap > (1 << 28)) return 0;
        cap <<= 1;
    }
    int* idx = (int*)malloc(sizeof(int) * (size_t)cap);
    if (!idx) return 0;
    for (int i = 0; i < cap; i++) idx[i] = -1;
    for (int e = 0; e < d->count; e++) {
        uint32_t h = hash_key(d->keys[e]) & (uint32_t)(cap - 1);
        while (idx[h] >= 0) h = (h + 1) & (uint32_t)(cap - 1);
        idx[h] = e;
    }
    free(d->index);
    d->index = idx;
    d->index_cap = cap;
    return 1;
}

int nova_dict_find(const NovaDict* d, NovaValue key) {
    if (!d || d->count == 0 || !d->index) return -1;
    uint32_t mask = (uint32_t)(d->index_cap - 1);
    uint32_t h = hash_key(key) & mask;
    for (int probes = 0; probes < d->index_cap; probes++) {
        int e = d->index[h];
        if (e < 0) return -1;
        if (keys_equal(d->keys[e], key)) return e;
        h = (h + 1) & mask;
    }
    return -1;
}

NovaValue* nova_dict_get(NovaDict* d, NovaValue key) {
    int e = nova_dict_find(d, key);
    return e >= 0 ? &d->values[e] : NULL;
}

/* key 에 value 를 넣는다 (둘 다 복사해서 가짐). 성공 1 */
int nova_dict_set(NovaDict* d, NovaValue key, NovaValue value) {
    if (!d || !nova_dict_key_ok(key)) return 0;
    int e = nova_dict_find(d, key);
    if (e >= 0) {
        NovaValue nv = nova_clone_value(value);
        nova_free_value(&d->values[e]);
        d->values[e] = nv;
        return 1;
    }
    if (d->count == d->capacity) {
        int cap = d->capacity ? d->capacity * 2 : 4;
        NovaValue* k = (NovaValue*)realloc(d->keys, sizeof(NovaValue) * (size_t)cap);
        if (!k) return 0;
        d->keys = k;
        NovaValue* v = (NovaValue*)realloc(d->values, sizeof(NovaValue) * (size_t)cap);
        if (!v) return 0;
        d->values = v;
        d->capacity = cap;
    }
    d->keys[d->count] = nova_clone_value(key);
    d->values[d->count] = nova_clone_value(value);
    d->count++;
    if (!d->index || d->count * 2 > d->index_cap) {
        if (!rebuild_index(d, d->count)) {
            d->count--;
            nova_free_value(&d->keys[d->count]);
            nova_free_value(&d->values[d->count]);
            return 0;
        }
    } else {
        uint32_t mask = (uint32_t)(d->index_cap - 1);
        uint32_t h = hash_key(key) & mask;
        while (d->index[h] >= 0) h = (h + 1) & mask;
        d->index[h] = d->count - 1;
    }
    return 1;
}

/* key 를 지운다. 지웠으면 1 (값은 out 으로 넘기거나 지움) */
int nova_dict_remove(NovaDict* d, NovaValue key, NovaValue* out) {
    int e = nova_dict_find(d, key);
    if (e < 0) return 0;
    nova_free_value(&d->keys[e]);
    if (out) *out = d->values[e];
    else nova_free_value(&d->values[e]);
    memmove(&d->keys[e], &d->keys[e + 1], sizeof(NovaValue) * (size_t)(d->count - e - 1));
    memmove(&d->values[e], &d->values[e + 1], sizeof(NovaValue) * (size_t)(d->count - e - 1));
    d->count--;
    rebuild_index(d, d->count > 0 ? d->count : 1);
    return 1;
}

int nova_dict_detach_for_mutation(NovaDict** dp) {
    if (!dp || !*dp || (*dp)->ref_count <= 0) return 0;
    NovaDict* cur = *dp;
    if (cur->ref_count == 1) return 1;
    NovaDict* copy = nova_dict_new();
    if (!copy) return 0;
    for (int i = 0; i < cur->count; i++) {
        if (!nova_dict_set(copy, cur->keys[i], cur->values[i])) {
            nova_dict_release(copy);
            return 0;
        }
    }
    nova_dict_release(cur);
    *dp = copy;
    return 1;
}

NovaValue nova_val_dict_take(NovaDict* d) {
    NovaValue v;
    memset(&v, 0, sizeof v);
    if (!d) {
        v.kind = VAL_NONE;
        return v;
    }
    v.kind = VAL_DICT;
    v.as.dict_val = d;
    return v;
}
