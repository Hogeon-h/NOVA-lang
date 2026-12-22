#ifndef NOVA_MEM_H
#define NOVA_MEM_H

#include "eval.h"

NovaValue nova_val_none(void);
NovaValue nova_val_bool(int b);
NovaValue nova_val_number(double n);
NovaValue nova_val_string_n(const char* src, int len);
NovaValue nova_val_list_take(NovaList* list);
NovaValue nova_val_func(const NovaStmt* decl, NovaEnv* closure);
NovaValue nova_val_class(NovaClass* cls);
NovaValue nova_val_instance(NovaInstance* inst);
NovaValue nova_val_bound_method(NovaBoundMethod* bm);

NovaValue nova_clone_value(NovaValue src);
void nova_free_value(NovaValue* val);

NovaList* nova_list_new(int initial_capacity);
NovaList* nova_list_retain(NovaList* list);
void nova_list_release(NovaList* list);
int nova_list_append(NovaList* list, NovaValue item);
int nova_list_insert_at(NovaList* list, int idx, NovaValue item);
void nova_list_clear_items(NovaList* list);
int nova_list_detach_for_mutation(NovaList** list_ptr);

NovaEnv* nova_env_new(NovaEnv* parent);
NovaEnv* nova_env_retain(NovaEnv* env);
void nova_env_release(NovaEnv* env);
void nova_env_clear_entries(NovaEnv* env);
void nova_env_free_nonlocals(NovaEnv* env);
int nova_env_find_name(const NovaEnv* env, const char* name, int len);
void nova_env_index_add(NovaEnv* env, int entry_index);

/* 순환 참조 수거 */
NovaHeap* nova_heap_new(void);
void nova_heap_attach_root(NovaHeap* heap, NovaEnv* globals);
/* 아무도 못 닿는 순환 (a.other = b, b.other = a 등) 을 푼다. 푼 객체 · 클래스 · env 수. 메모리가 모자라면 아무것도 안 하고 0 */
int nova_heap_collect(NovaHeap* heap);
/* evaluator 를 없앨 때: 마지막으로 수거하고, 호스트가 아직 들고 있는 것은 목록에서만 뺀다 */
void nova_heap_free(NovaHeap* heap);
/* 자동 수거를 시작할 살아 있는 객체 수 (0 = 자동 수거 끔) */
void nova_heap_set_threshold(NovaHeap* heap, int objects);
void nova_heap_maybe_collect(NovaHeap* heap);
void nova_gc_track_instance(NovaInstance* inst);
void nova_gc_track_class(NovaClass* cls);

/* 객체 만들기 · 속성 늘리기. add 는 val 의 소유권을 받는다 (실패하면 0, val 은 부른 쪽이 놓는다) */
NovaInstance* nova_instance_new(NovaClass* cls);
int nova_instance_add_prop(NovaInstance* inst, const char* name, int len, NovaValue val);

char* nova_dup_n(const char* s, int len);

void nova_func_decl_retain(const NovaStmt* decl);
void nova_func_decl_release(const NovaStmt* decl);

void nova_env_try_break_cycle(NovaEnv* env);
void nova_env_try_break_cycle_deep(NovaEnv* env);

/* 함수 호출용: value 의 소유권을 넘겨받아 env 에 넣는다 (복사 안 함). 실패해도 value 는 해제된다.
   owner 가 있으면 이름 문자열을 복사하지 않고 owner(함수 선언 AST)에서 빌려 쓴다 */
int nova_env_push_owned(NovaEnv* env, const NovaStmt* owner, const char* name, int len, NovaValue value);
/* 아무도 붙잡지 않은 env(ref_count == 1)를 비우되 배열은 남겨 둔다 → 다음 호출이 그대로 다시 쓴다 */
void nova_env_recycle(NovaEnv* env);
int nova_env_push_hidden(NovaEnv* env, const NovaStmt* owner, char* const* names, const int* lens, int n);
void nova_env_reveal(NovaEnv* env, int slot);
int nova_env_push_frame(NovaEnv* env, const NovaStmt* owner, char* const* names, const int* lens,
                        NovaValue* vals, int nvals, int nhidden);
/* nova_env_recycle 한 env 를 새 부모 아래에서 다시 쓴다 */
void nova_env_reuse(NovaEnv* env, NovaEnv* parent);

/* dict (dict.c) */
NovaDict* nova_dict_new(void);
NovaDict* nova_dict_retain(NovaDict* d);
void nova_dict_release(NovaDict* d);
void nova_dict_clear(NovaDict* d);
int nova_dict_key_ok(NovaValue k);
int nova_dict_find(const NovaDict* d, NovaValue key);
NovaValue* nova_dict_get(NovaDict* d, NovaValue key);
int nova_dict_set(NovaDict* d, NovaValue key, NovaValue value);
int nova_dict_remove(NovaDict* d, NovaValue key, NovaValue* out);
int nova_dict_detach_for_mutation(NovaDict** dp);
NovaValue nova_val_dict_take(NovaDict* d);

/* 자주 부르는 작은 값 함수의 인라인 버전.
   공개 함수(nova_val_number 등)는 mem.c 에 그대로 있다 (호스트 · GRIDLINE 용 ABI 유지).
   엔진 안쪽 파일만 아래 매크로로 인라인 버전을 쓴다. mem.c 는 NOVA_MEM_NO_INLINE 을 켜고 실제 함수를 정의한다 */
#include <stdint.h>
#include <string.h>
/* 길이가 같은 두 이름이 같은지. 이름은 짧아서 memcmp 를 부르는 것보다 바로 비교하는 게 빠르다 */
static inline int nova_name_same(const char* a, const char* b, int len) {
    size_t n = (size_t)len;
    if (n >= 8) {
        uint64_t x, y;
        if (n > 16) return memcmp(a, b, n) == 0;
        memcpy(&x, a, 8);
        memcpy(&y, b, 8);
        if (x != y) return 0;
        memcpy(&x, a + n - 8, 8);
        memcpy(&y, b + n - 8, 8);
        return x == y;
    }
    if (n >= 4) {
        uint32_t x, y;
        memcpy(&x, a, 4);
        memcpy(&y, b, 4);
        if (x != y) return 0;
        memcpy(&x, a + n - 4, 4);
        memcpy(&y, b + n - 4, 4);
        return x == y;
    }
    for (size_t i = 0; i < n; i++) if (a[i] != b[i]) return 0;
    return 1;
}

#ifndef NOVA_MEM_NO_INLINE
#include <string.h>

static inline NovaValue nova_val_none_inl(void) {
    NovaValue v;
    memset(&v, 0, sizeof(v));
    v.kind = VAL_NONE;
    return v;
}

static inline NovaValue nova_val_bool_inl(int b) {
    NovaValue v;
    memset(&v, 0, sizeof(v));
    v.kind = VAL_BOOL;
    v.as.bool_val = b ? 1 : 0;
    return v;
}

static inline NovaValue nova_val_number_inl(double n) {
    NovaValue v;
    memset(&v, 0, sizeof(v));
    v.kind = VAL_NUMBER;
    v.as.number_val = n;
    return v;
}

/* None · bool · 숫자는 참조 카운트가 없어서 복사 · 해제가 그냥 값 복사다 */
static inline NovaValue nova_clone_value_inl(NovaValue src) {
    if (src.kind == VAL_NONE || src.kind == VAL_BOOL || src.kind == VAL_NUMBER) return src;
    if (src.kind == VAL_INSTANCE && src.as.instance_val && src.as.instance_val->ref_count > 0) {
        src.as.instance_val->ref_count++;
        return src;
    }
    return nova_clone_value(src);
}

static inline void nova_free_value_inl(NovaValue* val) {
    if (!val) return;
    if (val->kind == VAL_NONE || val->kind == VAL_BOOL || val->kind == VAL_NUMBER) {
        val->kind = VAL_NONE;
        return;
    }
    if (val->kind == VAL_INSTANCE && val->as.instance_val && val->as.instance_val->ref_count > 1) {
        val->as.instance_val->ref_count--;
        memset(val, 0, sizeof *val);
        val->kind = VAL_NONE;
        return;
    }
    nova_free_value(val);
}

#define nova_val_none() nova_val_none_inl()
#define nova_val_bool(...) nova_val_bool_inl(__VA_ARGS__)
#define nova_val_number(...) nova_val_number_inl(__VA_ARGS__)
#define nova_clone_value(...) nova_clone_value_inl(__VA_ARGS__)
#define nova_free_value(...) nova_free_value_inl(__VA_ARGS__)
#endif


#endif