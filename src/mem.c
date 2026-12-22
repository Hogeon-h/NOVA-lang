#define NOVA_MEM_NO_INLINE /* 여기서 공개 함수를 정의하므로 mem.h 의 인라인 매크로를 끈다 */
#include "mem.h"
#include "nova_atomic.h"
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(_MSC_VER) && !defined(__clang__)
#define NOVA_THREAD_LOCAL __declspec(thread)
#else
#define NOVA_THREAD_LOCAL _Thread_local
#endif

#ifndef NOVA_GC_MIN_THRESHOLD
#define NOVA_GC_MIN_THRESHOLD 10000
#endif

struct NovaHeap {
    NovaGcLink envs, insts, classes; /* 원형 목록의 머리 */
    int live;      /* 목록에 걸린 것 수 */
    int threshold; /* live 가 이만큼 되면 자동 수거 (0 = 끔) */
    int min_threshold;
    int running;
};

static void gc_link(NovaHeap* h, NovaGcLink* head, NovaGcLink* l) {
    l->prev = head;
    l->next = head->next;
    head->next->prev = l;
    head->next = l;
    h->live++;
}

static void gc_unlink(NovaHeap* h, NovaGcLink* l) {
    if (!l->next) return;
    l->prev->next = l->next;
    l->next->prev = l->prev;
    l->prev = l->next = NULL;
    if (h) h->live--;
}

static NovaHeap* class_heap(const NovaClass* cls) {
    return cls && cls->closure ? cls->closure->heap : NULL;
}

static void nova_class_release(NovaClass* cls) {
    if (!cls || cls->ref_count <= 0) return;
    cls->ref_count--;
    if (cls->ref_count > 0) {
        /* 남은 참조가 정의된 env 의 변수 칸 하나뿐이면 그 env 와의 순환일 수 있다 */
        if (cls->ref_count == 1) nova_env_try_break_cycle(cls->closure);
        return;
    }
    gc_unlink(class_heap(cls), &cls->gc);
    free(cls->name);
    nova_env_release(cls->closure);
    if (cls->decl) nova_free_stmt((NovaStmt*)cls->decl);
    NovaClass* base = cls->base;
    if (cls->vars) nova_dict_release(cls->vars);
    for (int i = 0; i < cls->shape_count; i++) free(cls->shape[i]);
    free(cls->shape);
    free(cls);
    if (base) { /* 길게 이어진 상속도 스택을 안 넘치게 nova_free_value 로 */
        NovaValue bv;
        memset(&bv, 0, sizeof bv);
        bv.kind = VAL_CLASS;
        bv.as.class_val = base;
        nova_free_value(&bv);
    }
}

#define NOVA_SHAPE_MAX 64

static size_t instance_props_bytes(int cap) {
    return (size_t)cap * (sizeof(NovaValue) + sizeof(char*));
}

/* 객체와 속성 배열 (값들, 그 뒤에 이름들) 을 한 번에 잡는다 */
NovaInstance* nova_instance_new(NovaClass* cls) {
    int cap = cls ? cls->prop_guess : 0;
    NovaInstance* inst = (NovaInstance*)malloc(sizeof(NovaInstance) + instance_props_bytes(cap));
    if (!inst) return NULL;
    memset(inst, 0, sizeof *inst);
    inst->klass = cls;
    if (cls) cls->ref_count++;
    inst->ref_count = 1;
    inst->props_inline = 1;
    inst->in_shape = cls != NULL;
    if (cap > 0) {
        inst->prop_values = (NovaValue*)(void*)(inst + 1);
        inst->prop_names = (char**)(void*)(inst->prop_values + cap);
        inst->prop_capacity = cap;
    }
    nova_gc_track_instance(inst);
    return inst;
}

/* 다음 속성의 이름: 앞서 만든 객체와 같은 순서면 클래스의 것을 같이 쓴다.
   shape 는 처음부터 그 순서를 따라온 객체만 늘린다 → shape 안의 이름은 서로 다르다 */
static char* instance_prop_name(NovaInstance* inst, const char* name, int len) {
    NovaClass* cls = inst->klass;
    int i = inst->prop_count;
    if (inst->in_shape && i < cls->shape_count && (int)strlen(cls->shape[i]) == len &&
        nova_name_same(cls->shape[i], name, len)) return cls->shape[i];
    char* copy = nova_dup_n(name, len);
    if (!copy) return NULL;
    if (inst->in_shape && i == cls->shape_count && i < NOVA_SHAPE_MAX) {
        char** next = (i & 7) == 0 ? (char**)realloc(cls->shape, sizeof(char*) * (size_t)(i + 8)) : cls->shape;
        if (next) {
            cls->shape = next;
            cls->shape[cls->shape_count++] = copy;
            return copy;
        }
    }
    inst->in_shape = 0;
    return copy;
}

int nova_instance_add_prop(NovaInstance* inst, const char* name, int len, NovaValue val) {
    int n = inst->prop_count;
    if (n >= inst->prop_capacity) {
        if (inst->prop_capacity > INT_MAX / 2) return 0;
        int cap = inst->prop_capacity > 0 ? inst->prop_capacity * 2 : 8;
        NovaValue* values = (NovaValue*)malloc(instance_props_bytes(cap));
        if (!values) return 0;
        char** names = (char**)(void*)(values + cap);
        if (n > 0) {
            memcpy(values, inst->prop_values, sizeof(NovaValue) * (size_t)n);
            memcpy(names, inst->prop_names, sizeof(char*) * (size_t)n);
        }
        if (!inst->props_inline) free(inst->prop_values);
        inst->prop_values = values;
        inst->prop_names = names;
        inst->prop_capacity = cap;
        inst->props_inline = 0;
    }
    char* own = instance_prop_name(inst, name, len);
    if (!own) return 0;
    inst->prop_names[n] = own;
    inst->prop_values[n] = val;
    inst->prop_count++;
    return 1;
}

static void instance_clear_props(NovaInstance* inst) {
    int n = inst->prop_count;
    const NovaClass* cls = inst->klass;
    inst->prop_count = 0;
    for (int i = 0; i < n; i++) {
        if (!cls || i >= cls->shape_count || cls->shape[i] != inst->prop_names[i]) free(inst->prop_names[i]);
        nova_free_value(&inst->prop_values[i]);
    }
}

static void nova_instance_release(NovaInstance* inst) {
    if (!inst || inst->ref_count <= 0) return;
    inst->ref_count--;
    if (inst->ref_count > 0) return;
    gc_unlink(class_heap(inst->klass), &inst->gc);
    instance_clear_props(inst);
    if (!inst->props_inline) free(inst->prop_values);
    nova_class_release(inst->klass);
    free(inst);
}

static void nova_bound_method_release(NovaBoundMethod* bm) {
    if (!bm || bm->ref_count <= 0) return;
    bm->ref_count--;
    if (bm->ref_count > 0) return;
    nova_free_value(&bm->receiver);
    nova_free_value(&bm->method);
    free(bm);
}

NovaValue nova_val_none(void) {
    NovaValue v;
    memset(&v, 0, sizeof(v));
    v.kind = VAL_NONE;
    return v;
}

NovaValue nova_val_bool(int b) {
    NovaValue v;
    memset(&v, 0, sizeof(v));
    v.kind = VAL_BOOL;
    v.as.bool_val = b ? 1 : 0;
    return v;
}

NovaValue nova_val_number(double n) {
    NovaValue v;
    memset(&v, 0, sizeof(v));
    v.kind = VAL_NUMBER;
    v.as.number_val = n;
    return v;
}

NovaValue nova_val_string_n(const char* src, int len) {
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

NovaValue nova_val_list_take(NovaList* list) {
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

/* 함수 값이 붙잡는 AST: make 는 NovaStmt(STMT_FUNC_DEF), lambda 는 NovaExpr(EXPR_LAMBDA).
   두 구조체 모두 맨 앞이 kind 라서 kind 로 구분한다 (STMT_* 는 100 부터라 EXPR_* 와 안 겹침) */
void nova_func_decl_retain(const NovaStmt* decl) {
    if (!decl) return;
    if (decl->kind == STMT_FUNC_DEF) {
        NOVA_RC_INC(&((NovaStmt*)decl)->ref_count);
    } else if (((const NovaExpr*)decl)->kind == EXPR_LAMBDA) {
        nova_retain_expr((NovaExpr*)decl);
    }
}

void nova_func_decl_release(const NovaStmt* decl) {
    if (!decl) return;
    if (decl->kind == STMT_FUNC_DEF) {
        nova_free_stmt((NovaStmt*)decl);
    } else if (((const NovaExpr*)decl)->kind == EXPR_LAMBDA) {
        nova_free_expr((NovaExpr*)decl);
    }
}

NovaValue nova_val_func(const NovaStmt* decl, NovaEnv* closure) {
    NovaValue v;
    memset(&v, 0, sizeof(v));
    v.kind = VAL_FUNC;
    v.as.func_val.decl = decl;
    v.as.func_val.closure = nova_env_retain(closure);
    nova_func_decl_retain(decl);
    return v;
}

NovaValue nova_clone_value(NovaValue src) {
    if (src.kind == VAL_STRING) {
        return nova_val_string_n(src.as.string_val.chars, src.as.string_val.length);
    }
    if (src.kind == VAL_LIST) {
        NovaValue out = src;
        out.as.list_val = nova_list_retain(src.as.list_val);
        if (!out.as.list_val) {
            out.kind = VAL_NONE;
        }
        return out;
    }
    if (src.kind == VAL_DICT) {
        NovaValue out = src;
        out.as.dict_val = nova_dict_retain(src.as.dict_val);
        if (!out.as.dict_val) out.kind = VAL_NONE;
        return out;
    }
    if (src.kind == VAL_FUNC) {
        nova_func_decl_retain(src.as.func_val.decl);
        nova_env_retain(src.as.func_val.closure);
    } else if (src.kind == VAL_CLASS) {
        if (src.as.class_val && src.as.class_val->ref_count > 0) {
            src.as.class_val->ref_count++;
        }
    } else if (src.kind == VAL_INSTANCE) {
        if (src.as.instance_val && src.as.instance_val->ref_count > 0) {
            src.as.instance_val->ref_count++;
        }
    } else if (src.kind == VAL_BOUND_METHOD) {
        if (src.as.bound_method_val && src.as.bound_method_val->ref_count > 0) {
            src.as.bound_method_val->ref_count++;
        }
    }
    return src;
}

/* 자료가 아주 깊게 이어져 있으면 (연결 리스트 30만 칸 등) 놓는 일이 그만큼 재귀해서 C 스택이 넘친다.
   이 깊이를 넘으면 목록에 적어 두었다가 바깥에서 반복문으로 놓는다 */
#define NOVA_FREE_DEPTH_MAX 100
static NOVA_THREAD_LOCAL int free_depth;
static NOVA_THREAD_LOCAL NovaValue* free_later;
static NOVA_THREAD_LOCAL int free_later_count;
static NOVA_THREAD_LOCAL int free_later_cap;

static void free_value_now(NovaValue* val) {
    switch (val->kind) {
        case VAL_LIST:
            nova_list_release(val->as.list_val);
            break;
        case VAL_FUNC:
            nova_func_decl_release(val->as.func_val.decl);
            nova_env_release(val->as.func_val.closure);
            break;
        case VAL_CLASS:
            nova_class_release(val->as.class_val);
            break;
        case VAL_INSTANCE:
            nova_instance_release(val->as.instance_val);
            break;
        case VAL_BOUND_METHOD:
            nova_bound_method_release(val->as.bound_method_val);
            break;
        case VAL_DICT:
            nova_dict_release(val->as.dict_val);
            break;
        default:
            break;
    }
}

static void free_value_later(const NovaValue* val) {
    if (free_later_count == free_later_cap) {
        if (free_later_cap > INT_MAX / 2) return;
        int cap = free_later_cap ? free_later_cap * 2 : 64;
        NovaValue* p = (NovaValue*)realloc(free_later, sizeof(NovaValue) * (size_t)cap);
        if (!p) return; /* 메모리가 없으면 새는 쪽이 죽는 것보다 낫다 */
        free_later = p;
        free_later_cap = cap;
    }
    free_later[free_later_count++] = *val;
}

void nova_free_value(NovaValue* val) {
    if (!val) return;
    NovaValue v = *val;
    val->kind = VAL_NONE;
    if (v.kind == VAL_NONE || v.kind == VAL_BOOL || v.kind == VAL_NUMBER || v.kind == VAL_NATIVE_FUNC) return;
    memset(&val->as, 0, sizeof val->as);
    if (v.kind == VAL_STRING) {
        free(v.as.string_val.chars);
        return;
    }
    /* 다른 곳도 들고 있으면 수만 줄인다 (가장 흔한 경우) */
    if (v.kind == VAL_LIST && v.as.list_val && v.as.list_val->ref_count > 1) {
        v.as.list_val->ref_count--;
        return;
    }
    if (v.kind == VAL_INSTANCE && v.as.instance_val && v.as.instance_val->ref_count > 1) {
        v.as.instance_val->ref_count--;
        return;
    }
    if (v.kind == VAL_DICT && v.as.dict_val && v.as.dict_val->ref_count > 1) {
        v.as.dict_val->ref_count--;
        return;
    }
    if (free_depth >= NOVA_FREE_DEPTH_MAX) {
        free_value_later(&v);
        return;
    }
    free_depth++;
    free_value_now(&v);
    if (free_depth == 1 && free_later) {
        while (free_later_count > 0) {
            v = free_later[--free_later_count];
            free_value_now(&v);
        }
        free(free_later);
        free_later = NULL;
        free_later_cap = 0;
    }
    free_depth--;
}

NovaList* nova_list_new(int initial_capacity) {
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

NovaList* nova_list_retain(NovaList* list) {
    if (!list || list->ref_count <= 0) return NULL;
    if (list->ref_count == INT_MAX) return NULL;
    list->ref_count++;
    return list;
}

void nova_list_release(NovaList* list) {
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

int nova_list_append(NovaList* list, NovaValue item) {
    if (!list || list->ref_count <= 0 || list->count < 0 || list->count == INT_MAX) return 0;
    if (list->count >= list->capacity) {
        int next_cap = 4;
        if (list->capacity > 0) {
            if (list->capacity > INT_MAX / 2) return 0;
            next_cap = list->capacity * 2;
        }
        NovaValue* next_items = (NovaValue*)realloc(
            list->items, sizeof(NovaValue) * (size_t)next_cap);
        if (!next_items) return 0;
        list->items = next_items;
        list->capacity = next_cap;
    }
    list->items[list->count] = nova_clone_value(item);
    list->count++;
    return 1;
}

int nova_list_insert_at(NovaList* list, int idx, NovaValue item) {
    if (!list || list->ref_count <= 0 || list->count < 0 || list->count == INT_MAX ||
        idx < 0 || idx > list->count) {
        return 0;
    }
    if (list->count >= list->capacity) {
        int next_cap = 4;
        if (list->capacity > 0) {
            if (list->capacity > INT_MAX / 2) return 0;
            next_cap = list->capacity * 2;
        }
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
    list->items[idx] = nova_clone_value(item);
    list->count++;
    return 1;
}

void nova_list_clear_items(NovaList* list) {
    if (!list || list->ref_count <= 0) return;
    for (int i = 0; i < list->count; i++) {
        nova_free_value(&list->items[i]);
    }
    list->count = 0;
}

int nova_list_detach_for_mutation(NovaList** list_ptr) {
    if (!list_ptr || !*list_ptr || (*list_ptr)->ref_count <= 0) return 0;
    NovaList* cur = *list_ptr;
    if (cur->ref_count == 1) {
        return 1;
    }

    int cap = cur->count > cur->capacity ? cur->count : cur->capacity;
    NovaList* copy = nova_list_new(cap);
    if (!copy) return 0;

    for (int i = 0; i < cur->count; i++) {
        if (!nova_list_append(copy, cur->items[i])) {
            nova_list_release(copy);
            return 0;
        }
    }

    nova_list_release(cur);
    *list_ptr = copy;
    return 1;
}

NovaEnv* nova_env_retain(NovaEnv* env) {
    if (!env || env->ref_count <= 0) return NULL;
    if (env->ref_count == INT_MAX) return NULL;
    env->ref_count++;
    return env;
}

#define NOVA_ENV_INDEX_THRESHOLD 8

static uint32_t nova_env_hash_name(const char* name, int len) {
    uint32_t hash = 2166136261u;
    for (int i = 0; i < len; i++) {
        hash ^= (unsigned char)name[i];
        hash *= 16777619u;
    }
    return hash;
}

static void nova_env_index_disable(NovaEnv* env) {
    if (!env->name_index) return;
    free(env->name_index);
    env->name_index = NULL;
    env->name_index_capacity = 0;
}

static int nova_env_index_rebuild(NovaEnv* env) {
    int capacity = 16;
    while (env->count > capacity - capacity / 3) {
        if (capacity > INT_MAX / 2) return 0;
        capacity *= 2;
    }
    int* index = (int*)calloc((size_t)capacity, sizeof(int));
    if (!index) return 0;
    uint32_t mask = (uint32_t)(capacity - 1);
    for (int i = 0; i < env->count; i++) {
        if (env->name_lens[i] < 0) continue; /* 바이트코드가 미리 잡아 둔 칸 (아직 대입 전 = 안 보임) */
        uint32_t slot = nova_env_hash_name(env->names[i], env->name_lens[i]) & mask;
        while (index[slot] != 0) slot = (slot + 1) & mask;
        index[slot] = i + 1;
    }
    free(env->name_index);
    env->name_index = index;
    env->name_index_capacity = capacity;
    return 1;
}

int nova_env_find_name(const NovaEnv* env, const char* name, int len) {
    if (!env || !name || len < 0) return -1;
    if (env->count >= NOVA_ENV_INDEX_THRESHOLD && env->name_index &&
        env->name_index_capacity > 0) {
        uint32_t mask = (uint32_t)(env->name_index_capacity - 1);
        uint32_t slot = nova_env_hash_name(name, len) & mask;
        for (int probes = 0; probes < env->name_index_capacity; probes++) {
            int entry = env->name_index[slot];
            if (entry == 0) return -1;
            int index = entry - 1;
            if (env->name_lens[index] == len &&
                nova_name_same(env->names[index], name, len)) {
                return index;
            }
            slot = (slot + 1) & mask;
        }
        return -1;
    }
    for (int i = 0; i < env->count; i++) {
        if (env->name_lens[i] == len &&
            nova_name_same(env->names[i], name, len)) {
            return i;
        }
    }
    return -1;
}

void nova_env_index_add(NovaEnv* env, int entry_index) {
    if (!env || entry_index < 0 || entry_index >= env->count ||
        env->count < NOVA_ENV_INDEX_THRESHOLD) {
        return;
    }
    if (!env->name_index ||
        env->count > env->name_index_capacity - env->name_index_capacity / 3) {
        if (!nova_env_index_rebuild(env)) nova_env_index_disable(env);
        return;
    }
    uint32_t mask = (uint32_t)(env->name_index_capacity - 1);
    uint32_t slot = nova_env_hash_name(env->names[entry_index], env->name_lens[entry_index]) & mask;
    while (env->name_index[slot] != 0) slot = (slot + 1) & mask;
    env->name_index[slot] = entry_index + 1;
}

void nova_env_free_nonlocals(NovaEnv* env) {
    for (int i = 0; i < env->nonlocal_count; i++) free(env->nonlocal_names[i]);
    free(env->nonlocal_names);
    free(env->nonlocal_name_lens);
    env->nonlocal_names = NULL;
    env->nonlocal_name_lens = NULL;
    env->nonlocal_count = 0;
}

void nova_env_clear_entries(NovaEnv* env) {
    if (!env) return;

    char** names = env->names;
    NovaValue* values = env->values;
    int count = env->count;

    env->names = NULL;
    free(env->name_lens);
    env->name_lens = NULL;
    nova_env_index_disable(env);
    env->values = NULL;
    env->count = 0;
    env->capacity = 0;

    int borrowed = env->borrowed_names;
    const NovaStmt* owner = env->names_owner;
    env->borrowed_names = 0;
    env->names_owner = NULL;
    for (int i = 0; i < count; i++) {
        if (i >= borrowed) free(names[i]);
        nova_free_value(&values[i]);
    }
    free(names);
    nova_func_decl_release(owner);
    for (int i = 0; i < env->const_count; i++) free(env->consts[i]);
    free(env->consts);
    env->consts = NULL;
    env->const_count = 0;
    for (int i = 0; i < env->global_count; i++) free(env->global_names[i]);
    free(env->global_names);
    free(env->global_name_lens);
    env->global_names = NULL;
    env->global_name_lens = NULL;
    env->global_count = 0;
    env->global_capacity = 0;
    nova_env_free_nonlocals(env);
    free(values);
}

static void nova_env_dispose(NovaEnv* env) {
    if (!env) return;

    NovaEnv* parent = env->parent;
    env->parent = NULL;

    gc_unlink(env->heap, &env->gc);
    nova_env_clear_entries(env);
    free(env);

    nova_env_release(parent);
}

/* 값 하나 안에서 env 를 클로저로 잡은 함수 수. 이 env 만 들고 있는 (참조 1) 리스트 · dict · 객체 안도 본다:
   함수 안에서 lambda 를 리스트에 담아 두는 경우 (env → 리스트 → lambda → env) 도 순환이다.
   *budget 은 볼 수 있는 남은 값 수 (큰 자료를 매번 다 훑지 않게). 다 쓰면 -1 (모름 = 안 끊음) */
static int nova_value_self_refs(const NovaValue* v, const NovaEnv* env, int depth, int* budget) {
    if (--*budget < 0) return -1;
    if (v->kind == VAL_FUNC) return v->as.func_val.closure == env ? 1 : 0;
    if (depth >= 8) return 0;
    int n = 0;
    if (v->kind == VAL_LIST && v->as.list_val && v->as.list_val->ref_count == 1) {
        const NovaList* l = v->as.list_val;
        for (int i = 0; i < l->count; i++) {
            int k = nova_value_self_refs(&l->items[i], env, depth + 1, budget);
            if (k < 0) return -1;
            n += k;
        }
    } else if (v->kind == VAL_DICT && v->as.dict_val && v->as.dict_val->ref_count == 1) {
        const NovaDict* d = v->as.dict_val;
        for (int i = 0; i < d->count; i++) {
            int k = nova_value_self_refs(&d->values[i], env, depth + 1, budget);
            if (k < 0) return -1;
            n += k;
        }
    } else if (v->kind == VAL_INSTANCE && v->as.instance_val && v->as.instance_val->ref_count == 1) {
        const NovaInstance* inst = v->as.instance_val;
        for (int i = 0; i < inst->prop_count; i++) {
            int k = nova_value_self_refs(&inst->prop_values[i], env, depth + 1, budget);
            if (k < 0) return -1;
            n += k;
        }
    }
    return n;
}

/* 값 하나 안에서 cls 를 붙잡고 있는 참조 수 (그 클래스의 객체 · 물려받은 클래스). 모르면 -1 */
static int nova_value_class_refs(const NovaValue* v, const NovaClass* cls, int depth, int* budget) {
    if (--*budget < 0) return -1;
    if (depth >= 8) return 0;
    const NovaValue* items = NULL;
    int count = 0, n = 0;
    if (v->kind == VAL_CLASS && v->as.class_val) return v->as.class_val == cls ? 1 : 0;
    if (v->kind == VAL_LIST && v->as.list_val && v->as.list_val->ref_count == 1) {
        items = v->as.list_val->items;
        count = v->as.list_val->count;
    } else if (v->kind == VAL_DICT && v->as.dict_val && v->as.dict_val->ref_count == 1) {
        items = v->as.dict_val->values;
        count = v->as.dict_val->count;
    } else if (v->kind == VAL_INSTANCE && v->as.instance_val && v->as.instance_val->ref_count == 1) {
        n = v->as.instance_val->klass == cls ? 1 : 0;
        items = v->as.instance_val->prop_values;
        count = v->as.instance_val->prop_count;
    }
    for (int i = 0; i < count; i++) {
        int k = nova_value_class_refs(&items[i], cls, depth + 1, budget);
        if (k < 0) return -1;
        n += k;
    }
    return n;
}

/* env 의 i 번째 칸 클래스가 앞 칸에도 있는지 (B2 = B 처럼 이름이 둘). 두 번 세면 아직 쓰는 것을 지울 수 있다 */
static int nova_env_class_seen(const NovaEnv* env, int i) {
    for (int j = 0; j < i; j++) {
        if (env->values[j].kind == VAL_CLASS && env->values[j].as.class_val == env->values[i].as.class_val) return 1;
    }
    return 0;
}

/* env 의 변수들 (그 안의 객체 · 자식 클래스 · 클래스 변수 포함) 이 cls 를 붙잡은 수 */
static int nova_env_class_refs(const NovaEnv* env, const NovaClass* cls, int* budget) {
    int n = 0;
    for (int i = 0; i < env->count; i++) {
        const NovaValue* v = &env->values[i];
        int k = nova_value_class_refs(v, cls, 0, budget);
        if (k < 0) return -1;
        n += k;
        const NovaClass* c = v->kind == VAL_CLASS ? v->as.class_val : NULL;
        if (!c || c->closure != env || nova_env_class_seen(env, i)) continue;
        if (c->base == cls) n++;
        for (int j = 0; c->vars && j < c->vars->count; j++) {
            k = nova_value_class_refs(&c->vars->values[j], cls, 0, budget);
            if (k < 0) return -1;
            n += k;
        }
    }
    return n;
}

/* env 안에 저장된 것 중 자기 자신(env)을 클로저로 잡고 있는 개수 (모르면 -1).
   deep = 0 이면 칸에 바로 든 함수 · class 만 (참조가 줄 때마다 부르므로 싸게), 1 이면 리스트 · dict · 객체 안까지 */
static int nova_env_self_refs(const NovaEnv* env, int deep) {
    int n = 0;
    int budget = 4096;
    for (int i = 0; i < env->count; i++) {
        const NovaValue* v = &env->values[i];
        /* 함수 안에서 정의한 class 도 같은 순환 (class 는 정의된 env 를 잡음). 이 칸 말고 붙잡는 곳이 없을 때만 */
        if (v->kind == VAL_CLASS && v->as.class_val &&
            v->as.class_val->closure == env && v->as.class_val->ref_count == 1) {
            n++;
            continue;
        }
        if (deep && v->kind == VAL_CLASS && v->as.class_val && v->as.class_val->closure == env) {
            if (nova_env_class_seen(env, i)) continue;
            /* 이 함수 안에서 만든 객체 · 자식 클래스만 붙잡고 있으면 역시 순환 */
            int held_here = nova_env_class_refs(env, v->as.class_val, &budget);
            if (held_here < 0) return -1;
            if (v->as.class_val->ref_count == held_here) n++;
            continue;
        }
        if (!deep) {
            if (v->kind == VAL_FUNC && v->as.func_val.closure == env) n++;
            continue;
        }
        int k = nova_value_self_refs(v, env, 0, &budget);
        if (k < 0) return -1;
        n += k;
    }
    return n;
}

void nova_env_release(NovaEnv* env) {
    if (!env || env->ref_count <= 0) return;
    env->ref_count--;
    if (env->ref_count == 0) {
        nova_env_dispose(env);
        return;
    }
    if (!env->is_evaluator_root) nova_env_try_break_cycle(env);
}

/* 순환 참조 정리: 함수 안에서 정의한 함수(make/lambda)나 class 는 자기가 정의된 env 를 클로저로 잡고,
   그 env 는 그것을 변수로 들고 있어서 서로를 붙잡는다. 남은 참조가 전부 이런 자기 참조뿐이면
   밖에서 이 env 에 닿을 방법이 없으므로 내용을 비워 순환을 끊는다.
   밖으로 나간 경우(반환 · 다른 변수 · 리스트에 저장)는 그 복사본이 참조를 하나 더 들고 있어서 여기 안 걸린다 */
/* held = 부르는 쪽이 아직 들고 있어서 순환과 상관없는 참조 수 (그 참조는 부르는 쪽이 나중에 놓는다) */
static void nova_env_break_cycle_impl(NovaEnv* env, int deep, int held) {
    if (!env || env->ref_count <= held || env->is_evaluator_root) return;
    if (!deep && env->ref_count > env->count) return;
    if (env->ref_count - held == nova_env_self_refs(env, deep)) {
        env->ref_count++; /* 비우는 동안 해제되지 않게 */
        for (int i = 0; deep && i < env->count; i++) {
            /* 클래스 ↔ 클래스 변수의 순환을 먼저 끊는다 */
            NovaClass* cls = env->values[i].kind == VAL_CLASS ? env->values[i].as.class_val : NULL;
            if (cls && cls->closure == env && cls->vars) {
                NovaDict* vars = cls->vars;
                cls->vars = NULL;
                nova_dict_release(vars);
            }
        }
        nova_env_clear_entries(env);
        env->ref_count--;
        if (env->ref_count == 0) {
            nova_env_dispose(env);
        }
    }
}

void nova_env_try_break_cycle(NovaEnv* env) {
    nova_env_break_cycle_impl(env, 0, 0);
}

/* 함수 호출이 끝났을 때 한 번: 리스트 · dict · 객체 안에 담긴 클로저까지 본다.
   부르는 쪽이 참조 하나를 들고 있다 (그 뒤에 nova_env_release 로 놓는다) */
void nova_env_try_break_cycle_deep(NovaEnv* env) {
    nova_env_break_cycle_impl(env, 1, 1);
}

int nova_env_push_owned(NovaEnv* env, const NovaStmt* owner, const char* name, int len, NovaValue value) {
    if (!env || !name || len < 0) {
        nova_free_value(&value);
        return 0;
    }
    int idx = nova_env_find_name(env, name, len);
    if (idx >= 0) { /* 같은 이름이 또 오면 덮어쓴다 (env_set_local 과 같음) */
        nova_free_value(&env->values[idx]);
        env->values[idx] = value;
        return 1;
    }
    if (env->count >= env->capacity) {
        int next_cap = 8;
        if (env->capacity > 0) {
            if (env->capacity > INT_MAX / 2) {
                nova_free_value(&value);
                return 0;
            }
            next_cap = env->capacity * 2;
        }
        char** next_names = (char**)realloc(env->names, sizeof(char*) * (size_t)next_cap);
        if (!next_names) {
            nova_free_value(&value);
            return 0;
        }
        env->names = next_names;
        int* next_name_lens = (int*)realloc(env->name_lens, sizeof(int) * (size_t)next_cap);
        if (!next_name_lens) {
            nova_free_value(&value);
            return 0;
        }
        env->name_lens = next_name_lens;
        NovaValue* next_vals = (NovaValue*)realloc(env->values, sizeof(NovaValue) * (size_t)next_cap);
        if (!next_vals) {
            nova_free_value(&value);
            return 0;
        }
        env->values = next_vals;
        env->capacity = next_cap;
    }
    /* 재사용한 빈 env 가 다른 함수의 선언을 붙잡고 있으면 놓는다 (nova_env_recycle 참고) */
    if (env->count == 0 && owner && env->names_owner && env->names_owner != owner) {
        const NovaStmt* old_owner = env->names_owner;
        env->names_owner = NULL;
        nova_func_decl_release(old_owner);
    }
    /* 빌린 이름은 맨 앞에 연달아 있어야 한다 (해제할 때 앞의 borrowed_names 개만 건너뛴다) */
    int borrow = owner && env->borrowed_names == env->count &&
                 (env->names_owner == NULL || env->names_owner == owner);
    char* stored;
    if (borrow) {
        stored = (char*)name;
        if (!env->names_owner) {
            nova_func_decl_retain(owner);
            env->names_owner = owner;
        }
        env->borrowed_names++;
    } else {
        stored = nova_dup_n(name, len);
        if (!stored) {
            nova_free_value(&value);
            return 0;
        }
    }
    env->names[env->count] = stored;
    env->name_lens[env->count] = len;
    env->values[env->count] = value;
    env->count++;
    nova_env_index_add(env, env->count - 1);
    return 1;
}

/* 바이트코드(vm)용: 함수의 지역 변수 칸을 미리 잡아 둔다. 칸 번호가 고정되어 배열에서 바로 꺼낼 수 있다.
   대입하기 전에는 이름 길이를 음수(-1 - 길이)로 두어 이름으로 찾을 때 안 보이게 한다
   (대입 전에 읽으면 바깥 변수를 읽는 원래 동작 그대로). 이름은 owner(함수 선언)가 가진 것을 빌린다.
   빌린 이름이 맨 앞에 연달아 있어야 해서 그렇게 못 하면 0 을 돌려준다 (그럼 원래 실행기로 돈다) */
int nova_env_push_hidden(NovaEnv* env, const NovaStmt* owner, char* const* names, const int* lens, int n) {
    if (!env || !owner || n < 0) return 0;
    if (env->borrowed_names != env->count) return 0;
    if (env->names_owner && env->names_owner != owner) {
        if (env->count != 0) return 0;
        const NovaStmt* old_owner = env->names_owner;
        env->names_owner = NULL;
        nova_func_decl_release(old_owner);
    }
    if (env->count > INT_MAX - n) return 0;
    int need = env->count + n;
    if (need > env->capacity) {
        int next_cap = env->capacity > 0 ? env->capacity : 8;
        while (next_cap < need) {
            if (next_cap > INT_MAX / 2) return 0;
            next_cap *= 2;
        }
        char** next_names = (char**)realloc(env->names, sizeof(char*) * (size_t)next_cap);
        if (!next_names) return 0;
        env->names = next_names;
        int* next_name_lens = (int*)realloc(env->name_lens, sizeof(int) * (size_t)next_cap);
        if (!next_name_lens) return 0;
        env->name_lens = next_name_lens;
        NovaValue* next_vals = (NovaValue*)realloc(env->values, sizeof(NovaValue) * (size_t)next_cap);
        if (!next_vals) return 0;
        env->values = next_vals;
        env->capacity = next_cap;
    }
    if (!env->names_owner) {
        nova_func_decl_retain(owner);
        env->names_owner = owner;
    }
    for (int i = 0; i < n; i++) {
        env->names[env->count] = names[i];
        env->name_lens[env->count] = -1 - lens[i];
        env->values[env->count] = nova_val_none();
        env->count++;
        env->borrowed_names++;
    }
    return 1;
}

/* 바이트코드 함수끼리 부를 때: 빈 env 에 매개변수 값(가져감, 칸은 None 이 됨)과 숨은 지역 칸을 한 번에 넣는다.
   이름은 owner 가 가진 것을 빌린다 (같은 이름이 없다는 것은 컴파일할 때 확인함). 실패하면 0 (아무것도 안 바꿈) */
int nova_env_push_frame(NovaEnv* env, const NovaStmt* owner, char* const* names, const int* lens,
                        NovaValue* vals, int nvals, int nhidden) {
    if (!env || !owner || env->count != 0 || nvals < 0 || nhidden < 0 || nvals > INT_MAX - nhidden) return 0;
    int need = nvals + nhidden;
    if (need > env->capacity) {
        int next_cap = env->capacity > 0 ? env->capacity : 8;
        while (next_cap < need) {
            if (next_cap > INT_MAX / 2) return 0;
            next_cap *= 2;
        }
        char** next_names = (char**)realloc(env->names, sizeof(char*) * (size_t)next_cap);
        if (!next_names) return 0;
        env->names = next_names;
        int* next_name_lens = (int*)realloc(env->name_lens, sizeof(int) * (size_t)next_cap);
        if (!next_name_lens) return 0;
        env->name_lens = next_name_lens;
        NovaValue* next_vals = (NovaValue*)realloc(env->values, sizeof(NovaValue) * (size_t)next_cap);
        if (!next_vals) return 0;
        env->values = next_vals;
        env->capacity = next_cap;
    }
    if (env->names_owner != owner) {
        const NovaStmt* old_owner = env->names_owner;
        nova_func_decl_retain(owner);
        env->names_owner = owner;
        if (old_owner) nova_func_decl_release(old_owner);
    }
    for (int i = 0; i < nvals; i++) {
        env->names[i] = names[i];
        env->name_lens[i] = lens[i];
        env->values[i] = vals[i];
        vals[i].kind = VAL_NONE;
    }
    for (int i = nvals; i < need; i++) {
        env->names[i] = names[i];
        env->name_lens[i] = -1 - lens[i];
        env->values[i] = nova_val_none();
    }
    env->count = need;
    env->borrowed_names = need;
    nova_env_index_disable(env);
    if (need >= NOVA_ENV_INDEX_THRESHOLD && !nova_env_index_rebuild(env)) nova_env_index_disable(env);
    return 1;
}

/* 미리 잡아 둔 칸에 처음 대입할 때: 이름으로도 찾을 수 있게 한다 */
void nova_env_reveal(NovaEnv* env, int slot) {
    if (!env || slot < 0 || slot >= env->count || env->name_lens[slot] >= 0) return;
    env->name_lens[slot] = -1 - env->name_lens[slot];
    nova_env_index_add(env, slot);
}

void nova_env_recycle(NovaEnv* env) {
    if (!env || env->ref_count != 1 || env->is_evaluator_root) return;
    NovaEnv* parent = env->parent;
    env->parent = NULL;
    int count = env->count;
    int borrowed = env->borrowed_names;
    /* names_owner(함수 선언)는 놓지 않고 그대로 둔다: 같은 함수를 다시 부를 때(재귀 · 반복 호출)
       이 env 를 또 쓰면 선언을 다시 붙잡고 놓는 일(원자적 연산 두 번)을 건너뛸 수 있다.
       다른 함수가 이 env 를 쓰면 nova_env_push_owned 가, env 를 버릴 때는 nova_env_clear_entries 가 놓는다 */
    env->count = 0;
    env->borrowed_names = 0;
    nova_env_index_disable(env);
    for (int i = 0; i < count; i++) {
        if (i >= borrowed) free(env->names[i]);
        env->names[i] = NULL;
        NovaValueKind kind = env->values[i].kind;
        if (kind == VAL_NONE || kind == VAL_NUMBER || kind == VAL_BOOL) env->values[i].kind = VAL_NONE;
        else nova_free_value(&env->values[i]);
    }
    if (env->consts) { /* 함수 호출마다 오는 길이라 없는 것은 free 도 부르지 않는다 */
        for (int i = 0; i < env->const_count; i++) free(env->consts[i]);
        free(env->consts);
        env->consts = NULL;
        env->const_count = 0;
    }
    if (env->global_names || env->global_name_lens) {
        /* 배열은 남겨서 다음 호출이 다시 쓴다 */
        for (int i = 0; i < env->global_count; i++) free(env->global_names[i]);
        env->global_count = 0;
    }
    if (env->nonlocal_names) nova_env_free_nonlocals(env);
    nova_env_release(parent);
}

void nova_env_reuse(NovaEnv* env, NovaEnv* parent) {
    if (!env) return;
    env->parent = nova_env_retain(parent);
    env->ref_count = 1;
}

NovaEnv* nova_env_new(NovaEnv* parent) {
    NovaEnv* env = (NovaEnv*)calloc(1, sizeof(NovaEnv));
    if (!env) return NULL;
    env->parent = nova_env_retain(parent);
    env->ref_count = 1;
    env->heap = parent ? parent->heap : NULL;
    if (env->heap) gc_link(env->heap, &env->heap->envs, &env->gc);
    return env;
}

/* ---------------- 순환 참조 수거 ----------------
   참조 카운트만으로는 서로를 가리키는 객체가 안 풀린다. 살아 있는 객체 · 클래스 · env 를 전부 훑어
   "목록 안에서 온 참조" 를 빼고도 참조가 남는 것 (전역 · 실행 중인 함수 · C 가 들고 있는 값) 과
   거기서 닿는 것을 빼면, 남는 것은 아무도 못 닿는 순환이다. C 스택에 있는 값도 참조 카운트를 하나 들고
   있으므로 실행 중 어디서 불러도 안전하다. 순환에는 반드시 객체 · 클래스 · env 중 하나가 끼므로
   (리스트 · dict 는 고칠 때 복사되어 자기 자신을 못 담는다) 그 셋만 비우면 끊어진다 */
typedef enum { GC_ENV, GC_INST, GC_CLASS, GC_LIST, GC_DICT, GC_BOUND } GcKind;
typedef struct {
    GcKind kind;
    void* p;
} GcNode;

typedef struct {
    NovaHeap* heap;
    int marking;   /* 0 = 안에서 온 참조 빼기, 1 = 닿는 것 표시 */
    int failed;
    GcNode* found; /* 만난 리스트 · dict · 묶인 메서드 */
    int found_count, found_cap;
    GcNode* stack;
    int stack_count;
} Gc;

#define GC_OF(type, link) ((type*)(void*)((char*)(link) - offsetof(type, gc)))
#define GC_REACHED (-1)

static void gc_visit(Gc* g, GcKind kind, void* p) {
    if (!p || g->failed) return;
    int* refs = NULL;
    int rc = 0;
    switch (kind) {
        case GC_ENV: {
            NovaEnv* e = (NovaEnv*)p;
            if (e->heap != g->heap || !e->gc.next) return;
            refs = &e->gc.refs;
            break;
        }
        case GC_INST: {
            NovaInstance* o = (NovaInstance*)p;
            if (class_heap(o->klass) != g->heap || !o->gc.next) return;
            refs = &o->gc.refs;
            break;
        }
        case GC_CLASS: {
            NovaClass* c = (NovaClass*)p;
            if (class_heap(c) != g->heap || !c->gc.next) return;
            refs = &c->gc.refs;
            break;
        }
        case GC_LIST: refs = &((NovaList*)p)->gc_refs; rc = ((NovaList*)p)->ref_count; break;
        case GC_DICT: refs = &((NovaDict*)p)->gc_refs; rc = ((NovaDict*)p)->ref_count; break;
        case GC_BOUND: refs = &((NovaBoundMethod*)p)->gc_refs; rc = ((NovaBoundMethod*)p)->ref_count; break;
    }
    if (g->marking) {
        if (*refs == GC_REACHED) return;
        *refs = GC_REACHED;
        g->stack[g->stack_count].kind = kind;
        g->stack[g->stack_count++].p = p;
        return;
    }
    if (kind >= GC_LIST && *refs == 0) {
        if (rc <= 0) return;
        if (g->found_count == g->found_cap) {
            int cap = g->found_cap ? g->found_cap : 128;
            if (g->found_cap) cap = g->found_cap > INT_MAX / 2 ? 0 : g->found_cap * 2;
            GcNode* n = cap ? (GcNode*)realloc(g->found, sizeof(GcNode) * (size_t)cap) : NULL;
            if (!n) {
                g->failed = 1;
                return;
            }
            g->found = n;
            g->found_cap = cap;
        }
        g->found[g->found_count].kind = kind;
        g->found[g->found_count++].p = p;
        *refs = rc + 1; /* +1: 0 은 "처음 봄" */
    }
    if (--*refs < 1) g->failed = 1; /* 참조 수가 안 맞으면 건드리지 않는다 */
}

static void gc_visit_value(Gc* g, const NovaValue* v) {
    switch (v->kind) {
        case VAL_LIST: gc_visit(g, GC_LIST, v->as.list_val); break;
        case VAL_DICT: gc_visit(g, GC_DICT, v->as.dict_val); break;
        case VAL_FUNC: gc_visit(g, GC_ENV, v->as.func_val.closure); break;
        case VAL_CLASS: gc_visit(g, GC_CLASS, v->as.class_val); break;
        case VAL_INSTANCE: gc_visit(g, GC_INST, v->as.instance_val); break;
        case VAL_BOUND_METHOD: gc_visit(g, GC_BOUND, v->as.bound_method_val); break;
        default: break;
    }
}

static void gc_children(Gc* g, GcKind kind, void* p) {
    switch (kind) {
        case GC_ENV: {
            NovaEnv* e = (NovaEnv*)p;
            gc_visit(g, GC_ENV, e->parent);
            for (int i = 0; i < e->count; i++) gc_visit_value(g, &e->values[i]);
            break;
        }
        case GC_INST: {
            NovaInstance* o = (NovaInstance*)p;
            gc_visit(g, GC_CLASS, o->klass);
            for (int i = 0; i < o->prop_count; i++) gc_visit_value(g, &o->prop_values[i]);
            break;
        }
        case GC_CLASS: {
            NovaClass* c = (NovaClass*)p;
            gc_visit(g, GC_ENV, c->closure);
            gc_visit(g, GC_CLASS, c->base);
            gc_visit(g, GC_DICT, c->vars);
            break;
        }
        case GC_LIST: {
            NovaList* l = (NovaList*)p;
            for (int i = 0; i < l->count; i++) gc_visit_value(g, &l->items[i]);
            break;
        }
        case GC_DICT: {
            NovaDict* d = (NovaDict*)p;
            for (int i = 0; i < d->count; i++) gc_visit_value(g, &d->values[i]);
            break;
        }
        case GC_BOUND: {
            NovaBoundMethod* b = (NovaBoundMethod*)p;
            gc_visit_value(g, &b->receiver);
            gc_visit_value(g, &b->method);
            break;
        }
    }
}

static int* gc_refs_of(GcKind kind, void* p) {
    return kind == GC_LIST ? &((NovaList*)p)->gc_refs
         : kind == GC_DICT ? &((NovaDict*)p)->gc_refs : &((NovaBoundMethod*)p)->gc_refs;
}

#define GC_EACH(head, l) for (NovaGcLink* l = (head).next; l != &(head); l = l->next)

int nova_heap_collect(NovaHeap* heap) {
    if (!heap || heap->running || heap->live == 0) return 0;
    heap->running = 1;
    Gc g;
    memset(&g, 0, sizeof g);
    g.heap = heap;
    int freed = 0;

    GC_EACH(heap->envs, l) l->refs = GC_OF(NovaEnv, l)->ref_count + 1;
    GC_EACH(heap->insts, l) l->refs = GC_OF(NovaInstance, l)->ref_count + 1;
    GC_EACH(heap->classes, l) l->refs = GC_OF(NovaClass, l)->ref_count + 1;
    GC_EACH(heap->envs, l) gc_children(&g, GC_ENV, GC_OF(NovaEnv, l));
    GC_EACH(heap->insts, l) gc_children(&g, GC_INST, GC_OF(NovaInstance, l));
    GC_EACH(heap->classes, l) gc_children(&g, GC_CLASS, GC_OF(NovaClass, l));
    for (int i = 0; i < g.found_count && !g.failed; i++) gc_children(&g, g.found[i].kind, g.found[i].p);

    if (!g.failed) g.stack = (GcNode*)malloc(sizeof(GcNode) * ((size_t)heap->live + (size_t)g.found_count));
    if (g.stack) {
        /* 밖에서 (전역의 뿌리 · C) 잡고 있는 것부터 닿는 것을 전부 표시 */
        g.marking = 1;
        GC_EACH(heap->envs, l) if (l->refs > 1) gc_visit(&g, GC_ENV, GC_OF(NovaEnv, l));
        GC_EACH(heap->insts, l) if (l->refs > 1) gc_visit(&g, GC_INST, GC_OF(NovaInstance, l));
        GC_EACH(heap->classes, l) if (l->refs > 1) gc_visit(&g, GC_CLASS, GC_OF(NovaClass, l));
        for (int i = 0; i < g.found_count; i++) {
            if (*gc_refs_of(g.found[i].kind, g.found[i].p) > 1) gc_visit(&g, g.found[i].kind, g.found[i].p);
        }
        while (g.stack_count > 0) {
            GcNode n = g.stack[--g.stack_count];
            gc_children(&g, n.kind, n.p);
        }
    }
    for (int i = 0; i < g.found_count; i++) *gc_refs_of(g.found[i].kind, g.found[i].p) = 0;
    free(g.found);
    if (g.stack) {
        /* 표시 안 된 것을 하나씩 붙잡아 두고 (비우는 동안 사라지지 않게) 비운 뒤 놓는다 */
        GC_EACH(heap->envs, l) if (l->refs != GC_REACHED) {
            NovaEnv* e = GC_OF(NovaEnv, l);
            e->ref_count++;
            g.stack[freed].kind = GC_ENV;
            g.stack[freed++].p = e;
        }
        GC_EACH(heap->insts, l) if (l->refs != GC_REACHED) {
            NovaInstance* o = GC_OF(NovaInstance, l);
            o->ref_count++;
            g.stack[freed].kind = GC_INST;
            g.stack[freed++].p = o;
        }
        GC_EACH(heap->classes, l) if (l->refs != GC_REACHED) {
            NovaClass* c = GC_OF(NovaClass, l);
            c->ref_count++;
            g.stack[freed].kind = GC_CLASS;
            g.stack[freed++].p = c;
        }
        for (int i = 0; i < freed; i++) {
            if (g.stack[i].kind == GC_ENV) {
                nova_env_clear_entries((NovaEnv*)g.stack[i].p);
            } else if (g.stack[i].kind == GC_INST) {
                instance_clear_props((NovaInstance*)g.stack[i].p);
            } else {
                NovaClass* c = (NovaClass*)g.stack[i].p;
                NovaDict* vars = c->vars;
                c->vars = NULL;
                nova_dict_release(vars);
            }
        }
        for (int i = 0; i < freed; i++) {
            if (g.stack[i].kind == GC_ENV) nova_env_release((NovaEnv*)g.stack[i].p);
            else if (g.stack[i].kind == GC_INST) nova_instance_release((NovaInstance*)g.stack[i].p);
            else nova_class_release((NovaClass*)g.stack[i].p);
        }
        free(g.stack);
    }
    if (heap->threshold > 0) {
        int next = heap->live > INT_MAX / 2 ? INT_MAX : heap->live * 2;
        heap->threshold = next > heap->min_threshold ? next : heap->min_threshold;
    }
    heap->running = 0;
    return freed;
}

NovaHeap* nova_heap_new(void) {
    NovaHeap* h = (NovaHeap*)calloc(1, sizeof(NovaHeap));
    if (!h) return NULL;
    h->envs.prev = h->envs.next = &h->envs;
    h->insts.prev = h->insts.next = &h->insts;
    h->classes.prev = h->classes.next = &h->classes;
    h->threshold = h->min_threshold = NOVA_GC_MIN_THRESHOLD;
    return h;
}

void nova_heap_attach_root(NovaHeap* heap, NovaEnv* globals) {
    if (!heap || !globals || globals->heap) return;
    globals->heap = heap;
    gc_link(heap, &heap->envs, &globals->gc);
}

void nova_heap_set_threshold(NovaHeap* heap, int objects) {
    if (!heap) return;
    heap->threshold = heap->min_threshold = objects > 0 ? objects : 0;
}

void nova_heap_maybe_collect(NovaHeap* heap) {
#ifdef NOVA_GC_STRESS /* 시험용: 만들 때마다 수거 */
    nova_heap_collect(heap);
#else
    if (heap && heap->threshold > 0 && heap->live >= heap->threshold) nova_heap_collect(heap);
#endif
}

static void gc_detach_all(NovaGcLink* head) {
    for (NovaGcLink* l = head->next; l != head;) {
        NovaGcLink* next = l->next;
        l->prev = l->next = NULL;
        l = next;
    }
}

void nova_heap_free(NovaHeap* heap) {
    if (!heap) return;
    nova_heap_collect(heap);
    GC_EACH(heap->envs, l) GC_OF(NovaEnv, l)->heap = NULL;
    gc_detach_all(&heap->envs);
    gc_detach_all(&heap->insts);
    gc_detach_all(&heap->classes);
    free(heap);
}

void nova_gc_track_instance(NovaInstance* inst) {
    NovaHeap* h = inst ? class_heap(inst->klass) : NULL;
    if (h) gc_link(h, &h->insts, &inst->gc);
}

void nova_gc_track_class(NovaClass* cls) {
    NovaHeap* h = class_heap(cls);
    if (h) gc_link(h, &h->classes, &cls->gc);
}

char* nova_dup_n(const char* s, int len) {
    if (len < 0) len = 0;
    char* out = (char*)malloc((size_t)len + 1);
    if (!out) return NULL;
    if (len > 0 && s != NULL) {
        memcpy(out, s, (size_t)len);
    }
    out[len] = '\0';
    return out;
}