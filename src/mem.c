#define NOVA_MEM_NO_INLINE /* 여기서 공개 함수를 정의하므로 mem.h 의 인라인 매크로를 끈다 */
#include "mem.h"
#include "nova_atomic.h"
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static void nova_class_release(NovaClass* cls) {
    if (!cls || cls->ref_count <= 0) return;
    cls->ref_count--;
    if (cls->ref_count > 0) {
        /* 남은 참조가 정의된 env 의 변수 칸 하나뿐이면 그 env 와의 순환일 수 있다 */
        if (cls->ref_count == 1) nova_env_try_break_cycle(cls->closure);
        return;
    }
    free(cls->name);
    nova_env_release(cls->closure);
    if (cls->decl) nova_free_stmt((NovaStmt*)cls->decl);
    NovaClass* base = cls->base;
    if (cls->vars) nova_dict_release(cls->vars);
    free(cls);
    nova_class_release(base);
}

static void nova_instance_release(NovaInstance* inst) {
    if (!inst || inst->ref_count <= 0) return;
    inst->ref_count--;
    if (inst->ref_count > 0) return;
    for (int i = 0; i < inst->prop_count; i++) {
        free(inst->prop_names[i]);
        nova_free_value(&inst->prop_values[i]);
    }
    free(inst->prop_names);
    free(inst->prop_values);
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

void nova_free_value(NovaValue* val) {
    if (!val) return;
    if (val->kind == VAL_STRING) {
        free(val->as.string_val.chars);
        val->as.string_val.chars = NULL;
        val->as.string_val.length = 0;
    } else if (val->kind == VAL_LIST) {
        nova_list_release(val->as.list_val);
        val->as.list_val = NULL;
    } else if (val->kind == VAL_FUNC) {
        nova_func_decl_release(val->as.func_val.decl);
        nova_env_release(val->as.func_val.closure);
        val->as.func_val.decl = NULL;
        val->as.func_val.closure = NULL;
    } else if (val->kind == VAL_CLASS) {
        nova_class_release(val->as.class_val);
        val->as.class_val = NULL;
    } else if (val->kind == VAL_INSTANCE) {
        nova_instance_release(val->as.instance_val);
        val->as.instance_val = NULL;
    } else if (val->kind == VAL_BOUND_METHOD) {
        nova_bound_method_release(val->as.bound_method_val);
        val->as.bound_method_val = NULL;
    } else if (val->kind == VAL_DICT) {
        nova_dict_release(val->as.dict_val);
        val->as.dict_val = NULL;
    }
    val->kind = VAL_NONE;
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
                memcmp(env->names[index], name, (size_t)len) == 0) {
                return index;
            }
            slot = (slot + 1) & mask;
        }
        return -1;
    }
    for (int i = 0; i < env->count; i++) {
        if (env->name_lens[i] == len &&
            memcmp(env->names[i], name, (size_t)len) == 0) {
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
        nova_free_value(&env->values[i]);
    }
    if (env->consts) { /* 함수 호출마다 오는 길이라 없는 것은 free 도 부르지 않는다 */
        for (int i = 0; i < env->const_count; i++) free(env->consts[i]);
        free(env->consts);
        env->consts = NULL;
        env->const_count = 0;
    }
    if (env->global_names || env->global_name_lens) {
        for (int i = 0; i < env->global_count; i++) free(env->global_names[i]);
        free(env->global_names);
        free(env->global_name_lens);
        env->global_names = NULL;
        env->global_name_lens = NULL;
        env->global_count = 0;
        env->global_capacity = 0;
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
    return env;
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