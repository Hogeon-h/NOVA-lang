/* NOVA 바이트코드 (함수 몸체용). eval.c 맨 끝에서 한 번만 include 한다: eval.c 의 내부 함수
   (eval_expr · exec_stmt · call_value_checked …)를 그대로 써야 해서 따로 컴파일하지 않는다.

   - make 로 만든 함수를 처음 부를 때 몸체를 바이트코드로 한 번 바꿔 함수 선언에 붙여 둔다 (스레드 안전: CAS)
   - 지역 변수는 이름 대신 칸 번호로 읽고 쓴다. 칸은 호출 env 에 미리 잡아 두지만 대입 전에는
     이름으로 안 보이게 해서 (mem.c nova_env_push_hidden) 대입 전에 읽으면 바깥 변수를 읽는 원래 동작이 그대로다
   - 자주 쓰는 문장 · 식 (대입 · if · while · for · return · 숫자 연산 · 비교 · 함수 호출 · 인덱스 …)만 바이트코드로 하고
     나머지는 원래 실행기(eval_expr / exec_stmt)를 같은 env 로 불러서 실행한다. 그래서 언어 기능은 전부 그대로 돈다
   - 문장 수 (단계 한도) · 줄 번호 · 오류 메시지는 원래 실행기와 같다 */

#ifndef NOVA_VM_IMPL_INCLUDED
#define NOVA_VM_IMPL_INCLUDED

#include <stdint.h>

#if defined(_MSC_VER) && !defined(__clang__)
#define NOVA_PTR_LOAD(p) (*(void* const volatile*)(p))
#define NOVA_PTR_CAS(p, expect, desired) \
    (_InterlockedCompareExchangePointer((void* volatile*)(p), (desired), (expect)) == (expect))
#elif defined(__GNUC__) || defined(__clang__)
#define NOVA_PTR_LOAD(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)
static inline int nova_ptr_cas(void** p, void* expect, void* desired) {
    return __atomic_compare_exchange_n(p, &expect, desired, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}
#define NOVA_PTR_CAS(p, expect, desired) nova_ptr_cas((void**)(p), (expect), (desired))
#else
#define NOVA_PTR_LOAD(p) (*(p))
#define NOVA_PTR_CAS(p, expect, desired) (*(p) == (expect) ? (*(p) = (desired), 1) : 0)
#endif

#define NOVA_VM_FAILED ((void*)1)

typedef enum {
    OP_STEP,         /* line                      : 문장 하나 시작 (줄 번호 · 단계 한도) */
    OP_NUM,          /* idx                       : 숫자 상수 */
    OP_STR,          /* idx                       : 문자열 상수 */
    OP_TRUE, OP_FALSE, OP_NONE,
    OP_LOAD_LOCAL,   /* slot                      */
    OP_LOAD_NAME,    /* ptr(EXPR_VAR)             : 지역이 아닌 이름 (바깥 · 전역) */
    OP_STORE_LOCAL,  /* slot                      : 꺼내서 대입 */
    OP_COMPOUND,     /* slot op line              : x += 값 */
    OP_POP,
    OP_UNARY,        /* op line                   */
    OP_JUMP,         /* target                    */
    OP_JUMP_IF_FALSE,/* target                    : 꺼내서 거짓이면 */
    OP_AND,          /* target                    : 거짓이면 남기고 점프, 아니면 꺼냄 */
    OP_OR,           /* target                    */
    OP_RETURN,
    OP_RETURN_NONE,
    OP_EVAL,         /* ptr(expr)                 : 원래 실행기로 식 계산 */
    OP_EXEC,         /* ptr(stmt) break continue  : 원래 실행기로 문장 실행 (-1 = 반복문 밖) */
    OP_CALL,         /* argc line                 */
    OP_INDEX,        /* line                      */
    OP_LIST,         /* count line                */
    OP_RANGE_PREP,   /* argc temp line            : for i in range(...) 준비 */
    OP_RANGE_NEXT,   /* temp slot exit            */
    OP_ITER_PREP,    /* iter line                 : for x in 리스트 · dict · 문자열 준비 */
    OP_ITER_NEXT,    /* iter slot exit            */
    OP_ITER_END,     /* iter                      : 반복이 끝나면 붙잡은 값을 놓는다 */
    /* 합친 명령: 피연산자를 스택 대신 칸 · 상수에서 바로 읽는다 (명령 수가 줄어 빨라짐).
       피연산자 종류 k: 0 = 스택, 1 = 지역 칸, 2 = 숫자 상수 */
    OP_BINF,         /* op line ka a kb b dst     : dst = -1 이면 스택에, 아니면 그 칸에 대입 */
    OP_CMPJ,         /* op line ka a kb b target  : 비교가 거짓이면 점프 */
    /* 위 두 명령의 피연산자 종류별 판 (숫자끼리면 바로 계산, 아니면 위 일반 처리로) */
    OP_BINF_LL, OP_BINF_LK, OP_BINF_SK, OP_BINF_SS,
    OP_CMPJ_LL, OP_CMPJ_LK,
    OP_CMPJT_LL, OP_CMPJT_LK, /* 참이면 점프 (반복문 끝에서 처음으로) */
    OP_STEP2,        /* line1 line2               : 문장 두 개 (블록 + 첫 문장) */
    /* 이름으로 쓰는 판 (함수 밖 반복문 · 칸이 없는 이름) */
    OP_ASSIGN_NAME,  /* ptr(STMT_ASSIGN)          : 값을 꺼내 원래 대입 규칙대로 (const · global · += 포함) */
    OP_RANGE_NEXT_NAME, /* temp ptr(STMT_FOR) exit */
    OP_ITER_NEXT_NAME,  /* iter ptr(STMT_FOR) exit */
    OP_HALT,         /* 반복문 하나만 컴파일했을 때의 끝 */
    OP_INDEX_SET,    /* ptr(STMT_INDEX_ASSIGN)    : 대상 · 인덱스 · 값을 꺼내 원래 규칙대로 (CoW 포함) */
    OP_PROP_SET,     /* ptr(STMT_PROP_ASSIGN)     */
    OP_GETPROP,      /* slot ptr(EXPR_GET_PROP)   : 변수.속성 (slot -1 = 이름) */
    OP_METHOD_CHECK, /* slot ptr(EXPR_CALL) fallback : 변수.메서드(...) 를 바로 부를 수 있으면 [표시, self] 를 쌓음 */
    OP_CALL_METHOD,  /* argc line                 */
    OP_INDEX_L,      /* slot ki i line            : 지역[상수 · 지역] 을 복사 없이 (ki: 1 지역, 2 숫자, 3 문자열) */
    OP_INDEX_SET_L,  /* slot ki i ptr(stmt)       : 지역[상수 · 지역] = 값 (CoW 는 원래처럼) */
    OP_CHECK_LOCAL,  /* slot line                 : 그 변수가 있는지만 (없으면 원래와 같은 오류) */
    OP_BUILTIN,      /* 번호 argc ptr(EXPR_CALL)  : 인자를 꺼내 내장 함수 (len · min · abs …) 계산 */
    OP_LEN_VAR,      /* slot ptr(EXPR_CALL)       : len(변수) 를 복사 없이 */
    OP_PUSH_CHECK,   /* slot ptr(대상) fallback   : 대상이 리스트면 [리스트] 를 쌓음, 아니면 점프 */
    OP_PUSH,         /* slot ptr(대상) line       : [리스트, 값] → 대상에 값을 붙이고 [None] */
    OP_LOAD_FN,      /* ptr(EXPR_VAR)             : 바로 부를 함수를 빌린 표시로 (참조 카운트 없이). 다른 값이면 OP_LOAD_NAME 과 같음 */
    OP_CALL_FN       /* argc line                 : OP_LOAD_FN 으로 실은 것을 부른다 */
} NovaOp;

/* 스택에만 있는 값: 빌린 함수 (놓을 것이 없어서 nova_free_value 가 그냥 지나간다) */
#define VM_KIND_BORROWED_FN ((NovaValueKind)1000)
enum { VM_K_STACK = 0, VM_K_LOCAL = 1, VM_K_CONST = 2, VM_K_STR = 3 };

typedef struct {
    int32_t* code;
    int code_len, code_cap;
    double* nums;
    int num_count, num_cap;
    NovaValue* strs;
    int str_count, str_cap;
    const void** ptrs;
    int ptr_count, ptr_cap;
    char** slot_names; /* 모든 칸 (매개변수 + 지역) 의 이름 (이 chunk 가 가진 복사본) */
    int* slot_lens;
    NovaExpr** slot_exprs; /* 칸마다 이름 읽기용 식 노드 (숨은 칸을 이름으로 찾을 때 캐시 자리로 씀) */
    int slot_count, slot_cap;
    int base;          /* 매개변수 칸 수 (호출 때 env->count 가 이것이어야 한다) */
    int max_stack;
    int range_temps;   /* for-range 반복문 수 (반복문마다 숫자 3 개) */
    int iters;         /* for-in 반복문 수 */
    int fast_call;     /* 매개변수만 있는 함수 (기본값 · *args · **kwargs 없음): 바이트코드끼리 바로 부른다 */
} NovaChunk;

void nova_vm_chunk_free(void* p) {
    if (!p || p == NOVA_VM_FAILED) return;
    NovaChunk* c = (NovaChunk*)p;
    free(c->code);
    free(c->nums);
    for (int i = 0; i < c->str_count; i++) nova_free_value(&c->strs[i]);
    free(c->strs);
    free((void*)c->ptrs);
    for (int i = 0; i < c->slot_count; i++) {
        free(c->slot_names[i]);
        free(c->slot_exprs ? c->slot_exprs[i] : NULL);
    }
    free(c->slot_exprs);
    free(c->slot_names);
    free(c->slot_lens);
    free(c);
}

/* ---------------- 컴파일러 ---------------- */

#define VM_MAX_LOOP_DEPTH 64

typedef struct {
    NovaChunk* c;
    int ok;
    int depth;
    int loop_count;
    int pending_step_line; /* 블록 시작 문장 수를 다음 문장과 합쳐 센다 (0 = 없음) */
    int skip_step;         /* 이번 문장은 원래 실행기가 이미 셌다 (반복문 하나만 컴파일할 때) */
    int break_lists[VM_MAX_LOOP_DEPTH];   /* 이 반복문의 break 점프 자리 목록 (code 안에 연결 리스트로) */
    int continue_target[VM_MAX_LOOP_DEPTH];
    const NovaStmt* outer_body; /* global · nonlocal 이 있는 함수의 몸체 (없으면 NULL) */
} VmCompiler;

static int vm_grow(void** buf, int* cap, int need, size_t elem) {
    if (need <= *cap) return 1;
    int n = *cap > 0 ? *cap : 16;
    while (n < need) {
        if (n > INT_MAX / 2) return 0;
        n *= 2;
    }
    void* p = realloc(*buf, (size_t)n * elem);
    if (!p) return 0;
    *buf = p;
    *cap = n;
    return 1;
}

static int vm_emit(VmCompiler* k, int32_t w) {
    NovaChunk* c = k->c;
    if (!vm_grow((void**)&c->code, &c->code_cap, c->code_len + 1, sizeof(int32_t))) {
        k->ok = 0;
        return -1;
    }
    c->code[c->code_len] = w;
    return c->code_len++;
}

static void vm_stack(VmCompiler* k, int delta) {
    k->depth += delta;
    if (k->depth > k->c->max_stack) k->c->max_stack = k->depth;
}

static int vm_ptr(VmCompiler* k, const void* p) {
    NovaChunk* c = k->c;
    if (!vm_grow((void**)&c->ptrs, &c->ptr_cap, c->ptr_count + 1, sizeof(void*))) {
        k->ok = 0;
        return 0;
    }
    c->ptrs[c->ptr_count] = p;
    return c->ptr_count++;
}

static int vm_num(VmCompiler* k, double d) {
    NovaChunk* c = k->c;
    for (int i = 0; i < c->num_count; i++) {
        if (memcmp(&c->nums[i], &d, sizeof d) == 0) return i;
    }
    if (!vm_grow((void**)&c->nums, &c->num_cap, c->num_count + 1, sizeof(double))) {
        k->ok = 0;
        return 0;
    }
    c->nums[c->num_count] = d;
    return c->num_count++;
}

static int vm_find_slot(const NovaChunk* c, const char* name, int len) {
    for (int i = 0; i < c->slot_count; i++) {
        if (c->slot_lens[i] == len && memcmp(c->slot_names[i], name, (size_t)len) == 0) return i;
    }
    return -1;
}

static int vm_add_slot(VmCompiler* k, const char* name, int len) {
    if (!k->ok) return -1;
    NovaChunk* c = k->c;
    int s = vm_find_slot(c, name, len);
    if (s >= 0) return s;
    int old_cap = c->slot_cap;
    if (!vm_grow((void**)&c->slot_names, &c->slot_cap, c->slot_count + 1, sizeof(char*))) {
        k->ok = 0;
        return -1;
    }
    if (c->slot_cap != old_cap || !c->slot_lens) {
        int* nl = (int*)realloc(c->slot_lens, sizeof(int) * (size_t)c->slot_cap);
        if (nl) c->slot_lens = nl;
        NovaExpr** ne = (NovaExpr**)realloc(c->slot_exprs, sizeof(NovaExpr*) * (size_t)c->slot_cap);
        if (ne) c->slot_exprs = ne;
        if (!nl || !ne) {
            k->ok = 0;
            return -1;
        }
    }
    char* copy = nova_dup_n(name, len);
    NovaExpr* var = (NovaExpr*)calloc(1, sizeof(NovaExpr));
    if (!copy || !var) {
        free(copy);
        free(var);
        k->ok = 0;
        return -1;
    }
    var->kind = EXPR_VAR;
    var->ref_count = 1;
    var->as.ident.start = copy;
    var->as.ident.length = len;
    var->as.ident.cache_depth = -1;
    var->as.ident.cache_slot = -1;
    c->slot_names[c->slot_count] = copy;
    c->slot_lens[c->slot_count] = len;
    c->slot_exprs[c->slot_count] = var;
    return c->slot_count++;
}

static int vm_plain_call(const NovaExpr* e) {
    if (e->as.call.arg_names) {
        for (int i = 0; i < e->as.call.arg_count; i++)
            if (e->as.call.arg_names[i]) return 0;
    }
    if (e->as.call.arg_expansions) {
        for (int i = 0; i < e->as.call.arg_count; i++)
            if (e->as.call.arg_expansions[i] != NOVA_ARG_NORMAL) return 0;
    }
    return 1;
}

/* for i in range(...) 로 빠르게 돌 수 있는지 (원래 실행기와 같은 조건) */
static int vm_is_lazy_range_for(const NovaStmt* s) {
    const NovaExpr* it = s->as.for_stmt.iterable;
    return it && it->kind == EXPR_CALL && it->as.call.callee &&
           it->as.call.callee->kind == EXPR_VAR &&
           it->as.call.callee->as.ident.length == 5 &&
           strncmp(it->as.call.callee->as.ident.start, "range", 5) == 0 &&
           it->as.call.arg_count >= 1 && it->as.call.arg_count <= 3 &&
           !call_has_named_args(it) && s->as.for_stmt.more_count == 0 &&
           vm_plain_call(it);
}

/* 바이트코드로 못 만드는 함수: const (대입 검사) */
static int vm_scan_ok(const NovaStmt* s) {
    if (!s) return 1;
    switch (s->kind) {
        case STMT_ASSIGN:
            return !s->as.assign.is_const;
        case STMT_BLOCK:
            for (int i = 0; i < s->as.block.count; i++)
                if (!vm_scan_ok(s->as.block.items[i])) return 0;
            return 1;
        case STMT_IF:
            return vm_scan_ok(s->as.if_stmt.then_branch) && vm_scan_ok(s->as.if_stmt.else_branch);
        case STMT_WHILE:
            return vm_scan_ok(s->as.while_stmt.body);
        case STMT_FOR:
            return vm_scan_ok(s->as.for_stmt.body);
        case STMT_FOR_RANGE:
            return vm_scan_ok(s->as.for_range.body);
        case STMT_TRY_CATCH:
            return vm_scan_ok(s->as.try_catch.try_block) && vm_scan_ok(s->as.try_catch.catch_block) &&
                   vm_scan_ok(s->as.try_catch.finally_block);
        case STMT_MATCH:
            for (int i = 0; i < s->as.match_stmt.case_count; i++)
                if (!vm_scan_ok(s->as.match_stmt.bodies[i])) return 0;
            return 1;
        default:
            return 1; /* make · class 안은 그 함수의 일 */
    }
}

/* global · nonlocal 로 선언한 이름은 칸을 안 주고 언제나 이름으로 읽고 쓴다 (선언 전 · 후 규칙이 원래 실행기와 같게) */
static int vm_is_outer_name(const NovaStmt* s, const char* name, int len) {
    if (!s) return 0;
    switch (s->kind) {
        case STMT_GLOBAL:
            for (int i = 0; i < s->as.global_stmt.count; i++) {
                if (s->as.global_stmt.name_lengths[i] == len &&
                    memcmp(s->as.global_stmt.names[i], name, (size_t)len) == 0) return 1;
            }
            return 0;
        case STMT_BLOCK:
            for (int i = 0; i < s->as.block.count; i++)
                if (vm_is_outer_name(s->as.block.items[i], name, len)) return 1;
            return 0;
        case STMT_IF:
            return vm_is_outer_name(s->as.if_stmt.then_branch, name, len) ||
                   vm_is_outer_name(s->as.if_stmt.else_branch, name, len);
        case STMT_WHILE:
            return vm_is_outer_name(s->as.while_stmt.body, name, len);
        case STMT_FOR:
            return vm_is_outer_name(s->as.for_stmt.body, name, len);
        case STMT_FOR_RANGE:
            return vm_is_outer_name(s->as.for_range.body, name, len);
        case STMT_TRY_CATCH:
            return vm_is_outer_name(s->as.try_catch.try_block, name, len) ||
                   vm_is_outer_name(s->as.try_catch.catch_block, name, len) ||
                   vm_is_outer_name(s->as.try_catch.finally_block, name, len);
        case STMT_MATCH:
            for (int i = 0; i < s->as.match_stmt.case_count; i++)
                if (vm_is_outer_name(s->as.match_stmt.bodies[i], name, len)) return 1;
            return 0;
        default:
            return 0; /* make · class 안은 그 함수의 일 */
    }
}

static int vm_has_outer_decl(const NovaStmt* s) {
    if (!s) return 0;
    switch (s->kind) {
        case STMT_GLOBAL: return 1;
        case STMT_BLOCK:
            for (int i = 0; i < s->as.block.count; i++)
                if (vm_has_outer_decl(s->as.block.items[i])) return 1;
            return 0;
        case STMT_IF: return vm_has_outer_decl(s->as.if_stmt.then_branch) || vm_has_outer_decl(s->as.if_stmt.else_branch);
        case STMT_WHILE: return vm_has_outer_decl(s->as.while_stmt.body);
        case STMT_FOR: return vm_has_outer_decl(s->as.for_stmt.body);
        case STMT_FOR_RANGE: return vm_has_outer_decl(s->as.for_range.body);
        case STMT_TRY_CATCH:
            return vm_has_outer_decl(s->as.try_catch.try_block) || vm_has_outer_decl(s->as.try_catch.catch_block) ||
                   vm_has_outer_decl(s->as.try_catch.finally_block);
        case STMT_MATCH:
            for (int i = 0; i < s->as.match_stmt.case_count; i++)
                if (vm_has_outer_decl(s->as.match_stmt.bodies[i])) return 1;
            return 0;
        default: return 0;
    }
}

static void vm_add_local(VmCompiler* k, const char* name, int len) {
    if (k->outer_body && vm_is_outer_name(k->outer_body, name, len)) return;
    vm_add_slot(k, name, len);
}

/* 바이트코드가 직접 대입하는 이름에 칸을 미리 준다 (원래 실행기로 도는 문장 속 대입은 이름으로 찾아 쓰니 상관없음) */
static void vm_collect_slots(VmCompiler* k, const NovaStmt* s) {
    if (!s || !k->ok) return;
    switch (s->kind) {
        case STMT_ASSIGN:
            vm_add_local(k, s->as.assign.name_start, s->as.assign.name_length);
            break;
        case STMT_BLOCK:
            for (int i = 0; i < s->as.block.count; i++) vm_collect_slots(k, s->as.block.items[i]);
            break;
        case STMT_IF:
            vm_collect_slots(k, s->as.if_stmt.then_branch);
            vm_collect_slots(k, s->as.if_stmt.else_branch);
            break;
        case STMT_WHILE:
            vm_collect_slots(k, s->as.while_stmt.body);
            break;
        case STMT_FOR:
            if (s->as.for_stmt.more_count == 0)
                vm_add_local(k, s->as.for_stmt.var_start, s->as.for_stmt.var_length);
            vm_collect_slots(k, s->as.for_stmt.body);
            break;
        default:
            break;
    }
}

static void vm_expr(VmCompiler* k, const NovaExpr* e);

/* 이 식을 계산하는 동안 지금 함수의 변수가 바뀔 수 있는지 (리스트 내포는 반복 변수를 지금 env 에 넣는다) */
static int vm_expr_may_rebind(const NovaExpr* e) {
    if (!e) return 0;
    switch (e->kind) {
        case EXPR_LISTCOMP:
            return 1;
        case EXPR_LIST:
        case EXPR_DICT:
            for (int i = 0; i < e->as.list_literal.count; i++)
                if (vm_expr_may_rebind(e->as.list_literal.items[i])) return 1;
            return 0;
        case EXPR_INDEX:
            return vm_expr_may_rebind(e->as.index.target) || vm_expr_may_rebind(e->as.index.index);
        case EXPR_GET_PROP:
            return vm_expr_may_rebind(e->as.prop.target);
        case EXPR_UNARY:
            return vm_expr_may_rebind(e->as.unary.right);
        case EXPR_BINARY:
            return vm_expr_may_rebind(e->as.binary.left) || vm_expr_may_rebind(e->as.binary.right);
        case EXPR_CHAINED_CMP:
            for (int i = 0; i < e->as.chained_cmp.count; i++)
                if (vm_expr_may_rebind(e->as.chained_cmp.operands[i])) return 1;
            return 0;
        case EXPR_CALL:
            if (vm_expr_may_rebind(e->as.call.callee)) return 1;
            for (int i = 0; i < e->as.call.arg_count; i++)
                if (vm_expr_may_rebind(e->as.call.args[i])) return 1;
            return 0;
        case EXPR_TERNARY:
            return vm_expr_may_rebind(e->as.ternary.cond) || vm_expr_may_rebind(e->as.ternary.then_expr) ||
                   vm_expr_may_rebind(e->as.ternary.else_expr);
        case EXPR_FSTRING:
            for (int i = 0; i < e->as.fstring.count; i++)
                if (vm_expr_may_rebind(e->as.fstring.parts[i])) return 1;
            return 0;
        case EXPR_SLICE:
            return vm_expr_may_rebind(e->as.slice.target) || vm_expr_may_rebind(e->as.slice.start) ||
                   vm_expr_may_rebind(e->as.slice.end) || vm_expr_may_rebind(e->as.slice.step);
        case EXPR_LITERAL_NUMBER: case EXPR_LITERAL_STRING: case EXPR_LITERAL_BOOL:
        case EXPR_LITERAL_NONE: case EXPR_VAR: case EXPR_LAMBDA:
            return 0; /* 람다 몸체는 자기 env 에서 돈다 */
        default:
            return 1; /* 모르는 것은 조심 */
    }
}

/* 피연산자를 바로 읽을 수 있으면 (지역 칸 · 숫자 상수) 종류와 번호를 준다 */
static int vm_direct_operand(VmCompiler* k, const NovaExpr* e, int* kind, int* val) {
    if (!e) return 0;
    if (e->kind == EXPR_LITERAL_NUMBER) {
        *kind = VM_K_CONST;
        *val = vm_num(k, e->as.number_val);
        return 1;
    }
    if (e->kind == EXPR_VAR) {
        int slot = vm_find_slot(k->c, e->as.ident.start, e->as.ident.length);
        if (slot >= 0) {
            *kind = VM_K_LOCAL;
            *val = slot;
            return 1;
        }
    }
    return 0;
}

/* 왼쪽 · 오른쪽 피연산자 준비. 왼쪽을 바로 읽는 것은 오른쪽도 바로 읽을 때만:
   오른쪽 식이 왼쪽 값(리스트 등)을 바꿀 수 있어서 계산 순서를 원래와 같게 둔다 */
static void vm_operands(VmCompiler* k, const NovaExpr* l, const NovaExpr* r, int* ka, int* a, int* kb, int* b) {
    int rk = 0, rv = 0;
    int r_direct = vm_direct_operand(k, r, &rk, &rv);
    if (!(r_direct && vm_direct_operand(k, l, ka, a))) {
        vm_expr(k, l);
        *ka = VM_K_STACK;
        *a = 0;
    }
    if (r_direct) {
        *kb = rk;
        *b = rv;
    } else {
        vm_expr(k, r);
        *kb = VM_K_STACK;
        *b = 0;
    }
}

static void vm_binf(VmCompiler* k, const NovaExpr* e, int dst) {
    int ka, a, kb, b;
    vm_operands(k, e->as.binary.left, e->as.binary.right, &ka, &a, &kb, &b);
    int opc = OP_BINF;
    if (ka == VM_K_LOCAL && kb == VM_K_LOCAL) opc = OP_BINF_LL;
    else if (ka == VM_K_LOCAL && kb == VM_K_CONST) opc = OP_BINF_LK;
    else if (ka == VM_K_STACK && kb == VM_K_CONST) opc = OP_BINF_SK;
    else if (ka == VM_K_STACK && kb == VM_K_STACK) opc = OP_BINF_SS;
    vm_emit(k, opc);
    vm_emit(k, (int32_t)e->as.binary.op);
    vm_emit(k, e->line);
    vm_emit(k, ka);
    vm_emit(k, a);
    vm_emit(k, kb);
    vm_emit(k, b);
    vm_emit(k, dst);
    vm_stack(k, -(ka == VM_K_STACK) - (kb == VM_K_STACK) + (dst < 0 ? 1 : 0));
}

static int vm_is_cmp(NovaTokenType op) {
    return op == TOK_LT || op == TOK_LTE || op == TOK_GT || op == TOK_GTE || op == TOK_EQ || op == TOK_NEQ;
}

/* 조건식 계산 후 거짓이면 점프. 점프 자리를 돌려준다 (나중에 채움) */
static int vm_cond_jump(VmCompiler* k, const NovaExpr* cond) {
    if (cond && cond->kind == EXPR_BINARY && vm_is_cmp(cond->as.binary.op)) {
        int ka, a, kb, b;
        vm_operands(k, cond->as.binary.left, cond->as.binary.right, &ka, &a, &kb, &b);
        int opc = OP_CMPJ;
        if (ka == VM_K_LOCAL && kb == VM_K_LOCAL) opc = OP_CMPJ_LL;
        else if (ka == VM_K_LOCAL && kb == VM_K_CONST) opc = OP_CMPJ_LK;
        vm_emit(k, opc);
        vm_emit(k, (int32_t)cond->as.binary.op);
        vm_emit(k, cond->line);
        vm_emit(k, ka);
        vm_emit(k, a);
        vm_emit(k, kb);
        vm_emit(k, b);
        vm_stack(k, -(ka == VM_K_STACK) - (kb == VM_K_STACK));
        return vm_emit(k, 0);
    }
    vm_expr(k, cond);
    vm_emit(k, OP_JUMP_IF_FALSE);
    vm_stack(k, -1);
    return vm_emit(k, 0);
}

static void vm_fallback_expr(VmCompiler* k, const NovaExpr* e) {
    vm_emit(k, OP_EVAL);
    vm_emit(k, vm_ptr(k, e));
    vm_stack(k, 1);
}


/* 변수.메서드(인자...) */
static void vm_var_method_call(VmCompiler* k, const NovaExpr* e) {
    const NovaExpr* callee = e->as.call.callee;
    const NovaExpr* t = callee->as.prop.target;
    int base_depth = k->depth;
    int n = e->as.call.arg_count;
    vm_emit(k, OP_METHOD_CHECK);
    vm_emit(k, vm_find_slot(k->c, t->as.ident.start, t->as.ident.length));
    vm_emit(k, vm_ptr(k, e));
    int to_fallback = vm_emit(k, 0);
    vm_stack(k, 2);
    for (int i = 0; i < n; i++) vm_expr(k, e->as.call.args[i]);
    vm_emit(k, OP_CALL_METHOD);
    vm_emit(k, n);
    vm_emit(k, e->line);
    vm_stack(k, -(n + 2) + 1);
    vm_emit(k, OP_JUMP);
    int to_end = vm_emit(k, 0);
    if (k->ok) k->c->code[to_fallback] = k->c->code_len;
    k->depth = base_depth;
    vm_fallback_expr(k, e);
    if (k->ok) k->c->code[to_end] = k->c->code_len;
}

/* VM 이 바로 계산하는 내장 함수 (번호는 k_call_chain_builtins 의 순서 + 1). 아니면 0 */
enum { VM_B_TYPE = 2, VM_B_STR = 3, VM_B_MIN = 9, VM_B_MAX = 10, VM_B_ABS = 11, VM_B_FLOOR = 12, VM_B_ROUND = 13,
       VM_B_CEIL = 14, VM_B_LEN = 19, VM_B_PUSH = 20 };
static int vm_builtin_id(const NovaExpr* e) {
    const NovaExpr* callee = e->as.call.callee;
    if (!callee || callee->kind != EXPR_VAR || !vm_plain_call(e)) return 0;
    int id = is_call_chain_builtin(callee->as.ident.start, callee->as.ident.length);
    int n = e->as.call.arg_count;
    switch (id) {
        case VM_B_TYPE: case VM_B_STR: case VM_B_ABS: case VM_B_FLOOR: case VM_B_CEIL: case VM_B_LEN:
            return n == 1 ? id : 0;
        case VM_B_ROUND: return n == 1 || n == 2 ? id : 0;
        case VM_B_MIN: case VM_B_MAX: return n >= 1 && n <= 4 ? id : 0;
        case VM_B_PUSH: return n == 2 ? id : 0;
        default: return 0;
    }
}

/* 이 식을 계산하는 동안 스크립트의 다른 코드 (함수 · 메서드 · 내포) 가 절대 안 도는지 */
static int vm_expr_runs_no_code(const NovaExpr* e) {
    if (!e) return 0;
    switch (e->kind) {
        case EXPR_LITERAL_NUMBER: case EXPR_LITERAL_STRING: case EXPR_LITERAL_BOOL: case EXPR_LITERAL_NONE: case EXPR_VAR:
            return 1;
        case EXPR_UNARY:
            return vm_expr_runs_no_code(e->as.unary.right);
        case EXPR_BINARY:
            return vm_expr_runs_no_code(e->as.binary.left) && vm_expr_runs_no_code(e->as.binary.right);
        case EXPR_INDEX:
            return vm_expr_runs_no_code(e->as.index.target) && vm_expr_runs_no_code(e->as.index.index);
        case EXPR_GET_PROP:
            return vm_expr_runs_no_code(e->as.prop.target);
        case EXPR_CALL: {
            int id = vm_builtin_id(e);
            if (!id || id == VM_B_PUSH) return 0;
            for (int i = 0; i < e->as.call.arg_count; i++)
                if (!vm_expr_runs_no_code(e->as.call.args[i])) return 0;
            return 1;
        }
        default:
            return 0;
    }
}

/* push 의 대상: 변수 또는 변수.속성 이면 그 변수의 칸 (-1 = 이름으로), 아니면 -2 */
static int vm_push_base(VmCompiler* k, const NovaExpr* t) {
    const NovaExpr* var = t && t->kind == EXPR_GET_PROP ? t->as.prop.target : t;
    if (!var || var->kind != EXPR_VAR) return -2;
    return vm_find_slot(k->c, var->as.ident.start, var->as.ident.length);
}

/* xs.push(v) · push(xs, v). 대상이 리스트가 아니면 원래 실행기로 */
static void vm_push_call(VmCompiler* k, const NovaExpr* e, const NovaExpr* target, const NovaExpr* item) {
    int base = vm_push_base(k, target);
    int depth = k->depth;
    vm_emit(k, OP_PUSH_CHECK);
    vm_emit(k, base);
    vm_emit(k, vm_ptr(k, target));
    int to_fallback = vm_emit(k, 0);
    vm_stack(k, 1);
    vm_expr(k, item);
    vm_emit(k, OP_PUSH);
    vm_emit(k, base);
    vm_emit(k, vm_ptr(k, target));
    vm_emit(k, e->line);
    vm_stack(k, -1);
    vm_emit(k, OP_JUMP);
    int to_end = vm_emit(k, 0);
    if (k->ok) k->c->code[to_fallback] = k->c->code_len;
    k->depth = depth;
    vm_fallback_expr(k, e);
    if (k->ok) k->c->code[to_end] = k->c->code_len;
}

static void vm_expr(VmCompiler* k, const NovaExpr* e) {
    if (!k->ok) return;
    if (!e) {
        vm_emit(k, OP_NONE);
        vm_stack(k, 1);
        return;
    }
    switch (e->kind) {
        case EXPR_LITERAL_NUMBER:
            vm_emit(k, OP_NUM);
            vm_emit(k, vm_num(k, e->as.number_val));
            vm_stack(k, 1);
            return;
        case EXPR_LITERAL_STRING: {
            NovaChunk* c = k->c;
            NovaValue v = string_unescape_val(e->as.string_val.start, e->as.string_val.length);
            if (v.kind != VAL_STRING ||
                !vm_grow((void**)&c->strs, &c->str_cap, c->str_count + 1, sizeof(NovaValue))) {
                nova_free_value(&v);
                k->ok = 0;
                return;
            }
            c->strs[c->str_count] = v;
            vm_emit(k, OP_STR);
            vm_emit(k, c->str_count++);
            vm_stack(k, 1);
            return;
        }
        case EXPR_LITERAL_BOOL:
            vm_emit(k, e->as.bool_val ? OP_TRUE : OP_FALSE);
            vm_stack(k, 1);
            return;
        case EXPR_LITERAL_NONE:
            vm_emit(k, OP_NONE);
            vm_stack(k, 1);
            return;
        case EXPR_VAR: {
            int slot = vm_find_slot(k->c, e->as.ident.start, e->as.ident.length);
            if (slot >= 0) {
                vm_emit(k, OP_LOAD_LOCAL);
                vm_emit(k, slot);
                vm_emit(k, e->line);
            } else {
                vm_emit(k, OP_LOAD_NAME);
                vm_emit(k, vm_ptr(k, e));
            }
            vm_stack(k, 1);
            return;
        }
        case EXPR_BINARY: {
            NovaTokenType op = e->as.binary.op;
            if (op == TOK_AND || op == TOK_OR) {
                vm_expr(k, e->as.binary.left);
                int at = vm_emit(k, op == TOK_AND ? OP_AND : OP_OR);
                int patch = vm_emit(k, 0);
                vm_stack(k, -1);
                vm_expr(k, e->as.binary.right);
                if (k->ok) k->c->code[patch] = k->c->code_len;
                (void)at;
                return;
            }
            vm_binf(k, e, -1);
            return;
        }
        case EXPR_UNARY:
            vm_expr(k, e->as.unary.right);
            vm_emit(k, OP_UNARY);
            vm_emit(k, (int32_t)e->as.unary.op);
            vm_emit(k, e->line);
            return;
        case EXPR_TERNARY: {
            int to_else = vm_cond_jump(k, e->as.ternary.cond);
            vm_expr(k, e->as.ternary.then_expr);
            vm_emit(k, OP_JUMP);
            int to_end = vm_emit(k, 0);
            vm_stack(k, -1);
            if (k->ok) k->c->code[to_else] = k->c->code_len;
            vm_expr(k, e->as.ternary.else_expr);
            if (k->ok) k->c->code[to_end] = k->c->code_len;
            return;
        }
        case EXPR_INDEX: {
            const NovaExpr* t = e->as.index.target;
            const NovaExpr* ix = e->as.index.index;
            int tslot = (t && t->kind == EXPR_VAR) ? vm_find_slot(k->c, t->as.ident.start, t->as.ident.length) : -1;
            int ki = 0, iv = 0;
            if (tslot >= 0 && ix) {
                if (ix->kind == EXPR_LITERAL_STRING) {
                    NovaChunk* c = k->c;
                    NovaValue v = string_unescape_val(ix->as.string_val.start, ix->as.string_val.length);
                    if (v.kind == VAL_STRING &&
                        vm_grow((void**)&c->strs, &c->str_cap, c->str_count + 1, sizeof(NovaValue))) {
                        c->strs[c->str_count] = v;
                        ki = VM_K_STR;
                        iv = c->str_count++;
                    } else {
                        nova_free_value(&v);
                        k->ok = 0;
                        return;
                    }
                } else if (!vm_direct_operand(k, ix, &ki, &iv)) {
                    ki = 0;
                }
            }
            if (ki) {
                vm_emit(k, OP_INDEX_L);
                vm_emit(k, tslot);
                vm_emit(k, ki);
                vm_emit(k, iv);
                vm_emit(k, e->line);
                vm_stack(k, 1);
                return;
            }
        }
            vm_expr(k, e->as.index.target);
            vm_expr(k, e->as.index.index);
            vm_emit(k, OP_INDEX);
            vm_emit(k, e->line);
            vm_stack(k, -1);
            return;
        case EXPR_LIST: {
            int n = e->as.list_literal.count;
            for (int i = 0; i < n; i++) vm_expr(k, e->as.list_literal.items[i]);
            vm_emit(k, OP_LIST);
            vm_emit(k, n);
            vm_emit(k, e->line);
            vm_stack(k, 1 - n);
            return;
        }
        case EXPR_GET_PROP: {
            const NovaExpr* t = e->as.prop.target;
            if (t && t->kind == EXPR_VAR) {
                vm_emit(k, OP_GETPROP);
                vm_emit(k, vm_find_slot(k->c, t->as.ident.start, t->as.ident.length));
                vm_emit(k, vm_ptr(k, e));
                vm_stack(k, 1);
                return;
            }
            vm_fallback_expr(k, e);
            return;
        }
        case EXPR_CALL: {
            const NovaExpr* callee = e->as.call.callee;
            int bid = vm_builtin_id(e);
            if (bid == VM_B_PUSH) {
                if (vm_push_base(k, e->as.call.args[0]) != -2) {
                    vm_push_call(k, e, e->as.call.args[0], e->as.call.args[1]);
                    return;
                }
            } else if (bid == VM_B_LEN && e->as.call.args[0] && e->as.call.args[0]->kind == EXPR_VAR) {
                const NovaExpr* var = e->as.call.args[0];
                vm_emit(k, OP_LEN_VAR);
                vm_emit(k, vm_find_slot(k->c, var->as.ident.start, var->as.ident.length));
                vm_emit(k, vm_ptr(k, e));
                vm_stack(k, 1);
                return;
            } else if (bid) {
                int n = e->as.call.arg_count;
                for (int i = 0; i < n; i++) vm_expr(k, e->as.call.args[i]);
                vm_emit(k, OP_BUILTIN);
                vm_emit(k, bid);
                vm_emit(k, n);
                vm_emit(k, vm_ptr(k, e));
                vm_stack(k, 1 - n);
                return;
            }
            if (callee && callee->kind == EXPR_GET_PROP && callee->as.prop.name_length == 4 &&
                memcmp(callee->as.prop.name_start, "push", 4) == 0 && e->as.call.arg_count == 1 &&
                vm_plain_call(e) && vm_push_base(k, callee->as.prop.target) != -2) {
                /* 객체의 자기 push 메서드면: 아래에서 OP_METHOD_CHECK 를 거쳐야 빠르다 → 변수.push 만 두 길을 다 둔다 */
                if (callee->as.prop.target->kind == EXPR_GET_PROP) {
                    vm_push_call(k, e, callee->as.prop.target, e->as.call.args[0]);
                    return;
                }
                int base = vm_push_base(k, callee->as.prop.target);
                int depth = k->depth;
                vm_emit(k, OP_PUSH_CHECK);
                vm_emit(k, base);
                vm_emit(k, vm_ptr(k, callee->as.prop.target));
                int to_method = vm_emit(k, 0);
                vm_stack(k, 1);
                vm_expr(k, e->as.call.args[0]);
                vm_emit(k, OP_PUSH);
                vm_emit(k, base);
                vm_emit(k, vm_ptr(k, callee->as.prop.target));
                vm_emit(k, e->line);
                vm_stack(k, -1);
                vm_emit(k, OP_JUMP);
                int to_end = vm_emit(k, 0);
                if (k->ok) k->c->code[to_method] = k->c->code_len;
                k->depth = depth;
                vm_var_method_call(k, e);
                if (k->ok) k->c->code[to_end] = k->c->code_len;
                return;
            }
            /* 변수.메서드(인자): 인스턴스의 메서드면 바로, 아니면 (리스트 · 문자열 메서드 등) 원래 실행기로 */
            if (callee && callee->kind == EXPR_GET_PROP && callee->as.prop.target &&
                callee->as.prop.target->kind == EXPR_VAR && vm_plain_call(e)) {
                vm_var_method_call(k, e);
                return;
            }
            /* 내장 함수 (print · len · push …) 와 메서드 호출은 원래 실행기의 빠른 길이 따로 있다 */
            if (callee && callee->kind == EXPR_VAR && vm_plain_call(e) &&
                !is_call_chain_builtin(callee->as.ident.start, callee->as.ident.length)) {
                int n = e->as.call.arg_count;
                /* 인자를 계산하는 동안 아무 함수도 안 불리면, 부를 함수의 이름이 그 사이에 바뀔 수 없다 → 빌려도 된다 */
                int borrow = vm_find_slot(k->c, callee->as.ident.start, callee->as.ident.length) < 0;
                for (int i = 0; borrow && i < n; i++) borrow = vm_expr_runs_no_code(e->as.call.args[i]);
                if (borrow) {
                    vm_emit(k, OP_LOAD_FN);
                    vm_emit(k, vm_ptr(k, callee));
                    vm_stack(k, 1);
                } else {
                    vm_expr(k, callee);
                }
                for (int i = 0; i < n; i++) vm_expr(k, e->as.call.args[i]);
                vm_emit(k, borrow ? OP_CALL_FN : OP_CALL);
                vm_emit(k, n);
                vm_emit(k, e->line);
                vm_stack(k, -n);
                return;
            }
            vm_fallback_expr(k, e);
            return;
        }
        default:
            vm_fallback_expr(k, e);
            return;
    }
}

static void vm_flush_step(VmCompiler* k) {
    if (k->pending_step_line) {
        vm_emit(k, OP_STEP);
        vm_emit(k, k->pending_step_line - 1);
        k->pending_step_line = 0;
    }
}

static void vm_step(VmCompiler* k, const NovaStmt* s) {
    if (k->skip_step) {
        k->skip_step = 0;
        return;
    }
    if (k->pending_step_line) {
        vm_emit(k, OP_STEP2);
        vm_emit(k, k->pending_step_line - 1);
        vm_emit(k, s->line);
        k->pending_step_line = 0;
        return;
    }
    vm_emit(k, OP_STEP);
    vm_emit(k, s->line);
}

static void vm_fallback_stmt(VmCompiler* k, const NovaStmt* s) {
    vm_flush_step(k);
    vm_emit(k, OP_EXEC);
    vm_emit(k, vm_ptr(k, s));
    if (k->loop_count > 0) {
        /* break 자리는 반복문이 끝날 때 채운다 (break_lists 에 연결) */
        int at = vm_emit(k, k->break_lists[k->loop_count - 1]);
        k->break_lists[k->loop_count - 1] = at;
        vm_emit(k, k->continue_target[k->loop_count - 1]);
    } else {
        vm_emit(k, -1);
        vm_emit(k, -1);
    }
}

static int vm_loop_begin(VmCompiler* k, int continue_target) {
    if (k->loop_count >= VM_MAX_LOOP_DEPTH) {
        k->ok = 0;
        return 0;
    }
    k->break_lists[k->loop_count] = -1;
    k->continue_target[k->loop_count] = continue_target;
    k->loop_count++;
    return 1;
}

static void vm_loop_end(VmCompiler* k, int exit_target) {
    k->loop_count--;
    int at = k->break_lists[k->loop_count];
    while (at >= 0 && k->ok) {
        int next = k->c->code[at];
        k->c->code[at] = exit_target;
        at = next;
    }
}

static void vm_stmt(VmCompiler* k, const NovaStmt* s) {
    if (!k->ok || !s) return;
    switch (s->kind) {
        case STMT_PASS:
            vm_step(k, s);
            return;
        case STMT_BLOCK:
            vm_flush_step(k);
            k->pending_step_line = s->line + 1; /* 줄 번호 + 1 (0 = 없음) */
            for (int i = 0; i < s->as.block.count; i++) vm_stmt(k, s->as.block.items[i]);
            vm_flush_step(k);
            return;
        case STMT_EXPR:
            vm_step(k, s);
            vm_expr(k, s->as.expr);
            vm_emit(k, OP_POP);
            vm_stack(k, -1);
            return;
        case STMT_RETURN:
            vm_step(k, s);
            if (s->as.return_value) {
                vm_expr(k, s->as.return_value);
                vm_emit(k, OP_RETURN);
                vm_stack(k, -1);
            } else {
                vm_emit(k, OP_RETURN_NONE);
            }
            return;
        case STMT_ASSIGN: {
            int slot = vm_find_slot(k->c, s->as.assign.name_start, s->as.assign.name_length);
            if (slot < 0 || s->as.assign.is_const) {
                vm_step(k, s);
                vm_expr(k, s->as.assign.value);
                vm_emit(k, OP_ASSIGN_NAME);
                vm_emit(k, vm_ptr(k, s));
                vm_stack(k, -1);
                return;
            }
            vm_step(k, s);
            const NovaExpr* v = s->as.assign.value;
            if (s->as.assign.op == TOK_ASSIGN && v && v->kind == EXPR_BINARY &&
                v->as.binary.op != TOK_AND && v->as.binary.op != TOK_OR) {
                vm_binf(k, v, slot);
                return;
            }
            vm_expr(k, v);
            if (s->as.assign.op == TOK_ASSIGN) {
                vm_emit(k, OP_STORE_LOCAL);
                vm_emit(k, slot);
            } else {
                vm_emit(k, OP_COMPOUND);
                vm_emit(k, slot);
                vm_emit(k, (int32_t)s->as.assign.op);
                vm_emit(k, s->line);
            }
            vm_stack(k, -1);
            return;
        }
        case STMT_IF: {
            /* elif 는 원래 실행기처럼 문장 하나로 센다 (exec_if_chain) */
            vm_step(k, s);
            int end_list = -1;
            const NovaStmt* cur = s;
            for (;;) {
                int to_next = vm_cond_jump(k, cur->as.if_stmt.condition);
                vm_stmt(k, cur->as.if_stmt.then_branch);
                vm_emit(k, OP_JUMP);
                int j = vm_emit(k, end_list);
                end_list = j;
                if (k->ok) k->c->code[to_next] = k->c->code_len;
                const NovaStmt* next = cur->as.if_stmt.else_branch;
                if (!next) break;
                if (next->kind != STMT_IF) {
                    vm_stmt(k, next);
                    break;
                }
                vm_step(k, next);
                cur = next;
            }
            while (end_list >= 0 && k->ok) {
                int nx = k->c->code[end_list];
                k->c->code[end_list] = k->c->code_len;
                end_list = nx;
            }
            return;
        }
        case STMT_WHILE: {
            vm_step(k, s);
            int top = k->c->code_len;
            int to_exit = vm_cond_jump(k, s->as.while_stmt.condition);
            int body_start = k->c->code_len;
            if (!vm_loop_begin(k, top)) return;
            vm_stmt(k, s->as.while_stmt.body);
            /* 끝에서 조건을 다시 보고 참이면 몸체로 (점프 한 번 아낌). 피연산자가 칸 · 상수인 비교만 */
            const NovaExpr* cond = s->as.while_stmt.condition;
            int ka, a, kb, b;
            if (cond && cond->kind == EXPR_BINARY && vm_is_cmp(cond->as.binary.op) &&
                vm_direct_operand(k, cond->as.binary.right, &kb, &b) &&
                vm_direct_operand(k, cond->as.binary.left, &ka, &a) && ka == VM_K_LOCAL) {
                vm_emit(k, kb == VM_K_LOCAL ? OP_CMPJT_LL : OP_CMPJT_LK);
                vm_emit(k, (int32_t)cond->as.binary.op);
                vm_emit(k, cond->line);
                vm_emit(k, ka);
                vm_emit(k, a);
                vm_emit(k, kb);
                vm_emit(k, b);
                vm_emit(k, body_start);
            } else {
                vm_emit(k, OP_JUMP);
                vm_emit(k, top);
            }
            int exit = k->c->code_len;
            if (k->ok) k->c->code[to_exit] = exit;
            vm_loop_end(k, exit);
            return;
        }
        case STMT_FOR: {
            if (s->as.for_stmt.more_count != 0) break;
            int slot = vm_find_slot(k->c, s->as.for_stmt.var_start, s->as.for_stmt.var_length);
            vm_step(k, s);
            if (vm_is_lazy_range_for(s)) {
                const NovaExpr* it = s->as.for_stmt.iterable;
                int n = it->as.call.arg_count;
                for (int i = 0; i < n; i++) vm_expr(k, it->as.call.args[i]);
                int temp = k->c->range_temps++;
                vm_emit(k, OP_RANGE_PREP);
                vm_emit(k, n);
                vm_emit(k, temp);
                vm_emit(k, s->line);
                vm_stack(k, -n);
                int top = k->c->code_len;
                vm_emit(k, slot >= 0 ? OP_RANGE_NEXT : OP_RANGE_NEXT_NAME);
                vm_emit(k, temp);
                vm_emit(k, slot >= 0 ? slot : vm_ptr(k, s));
                int to_exit = vm_emit(k, 0);
                if (!vm_loop_begin(k, top)) return;
                vm_stmt(k, s->as.for_stmt.body);
                vm_emit(k, OP_JUMP);
                vm_emit(k, top);
                int exit = k->c->code_len;
                if (k->ok) k->c->code[to_exit] = exit;
                vm_loop_end(k, exit);
                return;
            }
            vm_expr(k, s->as.for_stmt.iterable);
            int iter = k->c->iters++;
            vm_emit(k, OP_ITER_PREP);
            vm_emit(k, iter);
            vm_emit(k, s->line);
            vm_stack(k, -1);
            int top = k->c->code_len;
            vm_emit(k, slot >= 0 ? OP_ITER_NEXT : OP_ITER_NEXT_NAME);
            vm_emit(k, iter);
            vm_emit(k, slot >= 0 ? slot : vm_ptr(k, s));
            int to_exit = vm_emit(k, 0);
            if (!vm_loop_begin(k, top)) return;
            vm_stmt(k, s->as.for_stmt.body);
            vm_emit(k, OP_JUMP);
            vm_emit(k, top);
            int exit = k->c->code_len;
            if (k->ok) k->c->code[to_exit] = exit;
            vm_loop_end(k, exit);
            vm_emit(k, OP_ITER_END);
            vm_emit(k, iter);
            return;
        }
        case STMT_INDEX_ASSIGN: {
            const NovaExpr* t = s->as.index_assign.target;
            const NovaExpr* ix = s->as.index_assign.index;
            int tslot = (t && t->kind == EXPR_VAR) ? vm_find_slot(k->c, t->as.ident.start, t->as.ident.length) : -1;
            /* 지역[상수] = 값: 대상 · 인덱스는 읽기만 하므로 값을 먼저 계산해도 원래와 같다 (대상이 바뀌는 경우는 일반 길) */
            if (tslot >= 0 && ix && s->as.index_assign.op == TOK_ASSIGN &&
                (ix->kind == EXPR_LITERAL_STRING || ix->kind == EXPR_LITERAL_NUMBER ||
                 (ix->kind == EXPR_VAR && vm_find_slot(k->c, ix->as.ident.start, ix->as.ident.length) >= 0)) &&
                s->as.index_assign.value && !vm_expr_may_rebind(s->as.index_assign.value)) {
                int ki = 0, iv = 0;
                if (ix->kind == EXPR_LITERAL_STRING) {
                    NovaChunk* c = k->c;
                    NovaValue v = string_unescape_val(ix->as.string_val.start, ix->as.string_val.length);
                    if (v.kind != VAL_STRING ||
                        !vm_grow((void**)&c->strs, &c->str_cap, c->str_count + 1, sizeof(NovaValue))) {
                        nova_free_value(&v);
                        k->ok = 0;
                        return;
                    }
                    c->strs[c->str_count] = v;
                    ki = VM_K_STR;
                    iv = c->str_count++;
                } else {
                    vm_direct_operand(k, ix, &ki, &iv);
                }
                vm_step(k, s);
                /* 원래 실행기는 대상 · 인덱스를 먼저 읽는다: 없는 변수면 값을 계산하기 전에 같은 오류를 낸다 */
                vm_emit(k, OP_CHECK_LOCAL);
                vm_emit(k, tslot);
                vm_emit(k, s->line);
                if (ki == VM_K_LOCAL) {
                    vm_emit(k, OP_CHECK_LOCAL);
                    vm_emit(k, iv);
                    vm_emit(k, s->line);
                }
                vm_expr(k, s->as.index_assign.value);
                vm_emit(k, OP_INDEX_SET_L);
                vm_emit(k, tslot);
                vm_emit(k, ki);
                vm_emit(k, iv);
                vm_emit(k, vm_ptr(k, s));
                vm_stack(k, -1);
                return;
            }
        }
            vm_step(k, s);
            vm_expr(k, s->as.index_assign.target);
            vm_expr(k, s->as.index_assign.index);
            vm_expr(k, s->as.index_assign.value);
            vm_emit(k, OP_INDEX_SET);
            vm_emit(k, vm_ptr(k, s));
            vm_stack(k, -3);
            return;
        case STMT_PROP_ASSIGN:
            vm_step(k, s);
            vm_expr(k, s->as.prop_assign.target);
            vm_expr(k, s->as.prop_assign.value);
            vm_emit(k, OP_PROP_SET);
            vm_emit(k, vm_ptr(k, s));
            vm_stack(k, -2);
            return;
        case STMT_BREAK:
        case STMT_CONTINUE:
            if (k->loop_count == 0) break; /* 반복문 밖: 원래 실행기가 흐름을 돌려준다 */
            vm_step(k, s);
            vm_emit(k, OP_JUMP);
            if (s->kind == STMT_CONTINUE) {
                vm_emit(k, k->continue_target[k->loop_count - 1]);
            } else {
                int at = vm_emit(k, k->break_lists[k->loop_count - 1]);
                k->break_lists[k->loop_count - 1] = at;
            }
            return;
        default:
            break;
    }
    vm_fallback_stmt(k, s);
}

static NovaChunk* vm_compile(const NovaStmt* decl) {
    if (!decl || decl->kind != STMT_FUNC_DEF || !decl->as.func_def.body) return NULL;
    if (!vm_scan_ok(decl->as.func_def.body)) return NULL;
    NovaChunk* c = (NovaChunk*)calloc(1, sizeof(NovaChunk));
    if (!c) return NULL;
    VmCompiler k;
    memset(&k, 0, sizeof k);
    k.c = c;
    k.ok = 1;
    /* 매개변수 칸: call_value_kw_impl 이 넣는 순서 그대로 */
    for (int i = 0; i < decl->as.func_def.param_count; i++) {
        int before = c->slot_count;
        vm_add_slot(&k, decl->as.func_def.params[i], decl->as.func_def.param_lengths[i]);
        if (c->slot_count == before) k.ok = 0; /* 같은 이름 매개변수 두 개 */
    }
    if (decl->as.func_def.vararg_name) {
        int before = c->slot_count;
        vm_add_slot(&k, decl->as.func_def.vararg_name, decl->as.func_def.vararg_len);
        if (c->slot_count == before) k.ok = 0;
    }
    if (decl->as.func_def.kwarg_name) {
        int before = c->slot_count;
        vm_add_slot(&k, decl->as.func_def.kwarg_name, decl->as.func_def.kwarg_len);
        if (c->slot_count == before) k.ok = 0;
    }
    c->base = c->slot_count;
    c->fast_call = !decl->as.func_def.vararg_name && !decl->as.func_def.kwarg_name;
    for (int i = 0; c->fast_call && i < decl->as.func_def.param_count; i++) {
        if (decl->as.func_def.default_values && decl->as.func_def.default_values[i]) c->fast_call = 0;
    }
    if (vm_has_outer_decl(decl->as.func_def.body)) {
        k.outer_body = decl->as.func_def.body;
        for (int i = 0; k.ok && i < c->slot_count; i++) /* 매개변수를 다시 global 로 선언: 드물고 헷갈리니 원래 실행기로 */
            if (vm_is_outer_name(k.outer_body, c->slot_names[i], c->slot_lens[i])) k.ok = 0;
    }
    vm_collect_slots(&k, decl->as.func_def.body);
    vm_stmt(&k, decl->as.func_def.body);
    vm_emit(&k, OP_RETURN_NONE);
    if (!k.ok || k.depth != 0) {
        nova_vm_chunk_free(c);
        return NULL;
    }
    return c;
}

/* 반복문 하나 (함수 밖 코드 등) 를 이름 모드로: 지역 칸 없이 이름으로 읽고 쓴다 */
static NovaChunk* vm_compile_loop(const NovaStmt* loop) {
    NovaChunk* c = (NovaChunk*)calloc(1, sizeof(NovaChunk));
    if (!c) return NULL;
    VmCompiler k;
    memset(&k, 0, sizeof k);
    k.c = c;
    k.ok = 1;
    k.skip_step = 1; /* exec_stmt 가 이 반복문을 이미 셌다 */
    vm_stmt(&k, loop);
    vm_emit(&k, OP_HALT);
    if (!k.ok || k.depth != 0) {
        nova_vm_chunk_free(c);
        return NULL;
    }
    return c;
}

/* 함수 선언의 바이트코드 (처음이면 만든다). 못 만들면 NULL */
static NovaChunk* vm_chunk_for(const NovaStmt* decl) {
#ifdef NOVA_NO_VM
    (void)decl;
    (void)vm_compile;
    return NULL;
#else
    void** slot = (void**)&((NovaStmt*)decl)->as.func_def.vm_chunk;
    void* cur = NOVA_PTR_LOAD(slot);
    if (cur == NOVA_VM_FAILED) return NULL;
    if (cur) return (NovaChunk*)cur;
    NovaChunk* made = vm_compile(decl);
    void* want = made ? (void*)made : NOVA_VM_FAILED;
    if (!NOVA_PTR_CAS(slot, NULL, want)) {
        /* 다른 스레드가 먼저 만들었다 */
        nova_vm_chunk_free(made);
        cur = NOVA_PTR_LOAD(slot);
        return cur == NOVA_VM_FAILED ? NULL : (NovaChunk*)cur;
    }
    return made;
#endif
}

/* ---------------- 실행기 ---------------- */

typedef struct {
    NovaValue value; /* 붙잡은 리스트 · 문자열 */
    long pos;
} VmIter;

/* 칸에 값 넣기 (값은 가져간다). 아직 숨은 칸이면 이름으로 찾아 본다:
   원래 실행기로 돈 문장이 같은 이름을 먼저 만들었으면 그 칸을 쓰고, 아니면 숨은 칸을 드러낸다 */
static void vm_store_slot(NovaEnv* env, const NovaChunk* c, int slot, const NovaValue* vp) {
    NovaValue v = *vp;
    if (env->name_lens[slot] < 0) {
        int other = nova_env_find_name(env, c->slot_names[slot], c->slot_lens[slot]);
        if (other >= 0) {
            NovaValue old = env->values[other];
            env->values[other] = v;
            nova_free_value(&old);
            return;
        }
        nova_env_reveal(env, slot);
    }
    NovaValue old = env->values[slot];
    env->values[slot] = v;
    nova_free_value(&old);
}

/* 칸 읽기 (빌린 값). 숨은 칸이면 이름으로 (원래 실행기와 같은 결과). 없으면 NULL */
static const NovaValue* vm_load_slot(const NovaEvaluator* eval, NovaEnv* env, int slot, NovaExpr* var) {
    if (env->name_lens[slot] >= 0) return &env->values[slot];
    return env_lookup_var_cached(eval, env, var);
}

static void vm_undefined(NovaEvaluator* eval, const NovaExpr* var) {
    runtime_errorf(eval, var->line, "Undefined variable '%.*s'", var->as.ident.length, var->as.ident.start);
}

static void vm_undefined_at(NovaEvaluator* eval, const NovaChunk* c, int slot, int line) {
    runtime_errorf(eval, line, "Undefined variable '%.*s'", c->slot_lens[slot], c->slot_names[slot]);
}

static NovaExecResult vm_run(NovaEvaluator* eval, NovaEnv* env, const NovaChunk* c);

/* 바이트코드 함수를 바로 부른다 (call_value_checked → call_value_kw_impl 와 결과가 같은 짧은 길).
   method = 2 면 fn 은 빌린 함수 표시다 (OP_LOAD_FN). 도는 동안 env 가 선언과 바깥 env 를 붙잡고 있다.
   method = 1 이면 fn 은 값이 아니라 표시다 (func_val 에 빌린 선언 · 클로저만 있고 args[0] 이 self).
   부르고 나면 인자와 fn 을 놓고 결과를 *out 에 넣는다 (out 은 fn 자리여도 된다).
   이 길로 못 가면 0 을 돌려주고 아무것도 안 바꾼다. 재귀마다 쌓이는 프레임이라 지역 변수를 적게 둔다 */
static NOVA_NOINLINE int vm_fast_call(NovaEvaluator* eval, NovaValue* fn, int method, NovaValue* args, int argc,
                                      int line, NovaValue* out) {
    if (!method && fn->kind != VAL_FUNC) return 0;
    const NovaStmt* decl = fn->as.func_val.decl;
    if (!decl) return 0;
    if (decl->kind != STMT_FUNC_DEF || decl->as.func_def.param_count != argc) return 0;
    NovaChunk* fc = vm_chunk_for(decl);
    if (!fc || !fc->fast_call || fc->base != argc) return 0;

#if defined(_MSC_VER)
    const char* here = (const char*)_AddressOfReturnAddress();
#else
    const char* here = (const char*)__builtin_frame_address(0);
#endif
    if (eval->call_depth == 0 || !eval->stack_base) eval->stack_base = here;
    ptrdiff_t used = eval->stack_base - here;
    if (used < 0) used = -used;
    if (eval->call_depth >= NOVA_MAX_CALL_DEPTH || used > nova_max_stack_bytes) return 0; /* 일반 길이 오류를 낸다 */

    NovaEnv* env = call_env_acquire(eval, fn->as.func_val.closure ? fn->as.func_val.closure : eval->globals);
    if (!env) return 0;
    /* 메서드 안에서 self 를 바꿔도 객체 (→ 클래스 → 선언) 가 살아 있게 붙잡는다 */
    NovaValue keep_self = method == 1 ? nova_clone_value(args[0]) : nova_val_none();
    if (!nova_env_push_frame(env, decl, fc->slot_names, fc->slot_lens, args, argc, fc->slot_count - fc->base)) {
        nova_free_value(&keep_self);
        call_env_finish(eval, env);
        return 0;
    }
    eval->call_depth++;
    NovaExecResult r = vm_run(eval, env, fc);
    eval->call_depth--;
    if (eval->call_depth == 0) eval->stack_base = NULL;
    call_env_finish(eval, env);
    nova_free_value(&keep_self);
    if (!method) nova_free_value(fn);
    if (r.flow == FLOW_RETURN) {
        *out = r.value;
    } else {
        nova_free_value(&r.value);
        *out = nova_val_none();
        if (!eval->had_error && (r.flow == FLOW_BREAK || r.flow == FLOW_CONTINUE)) {
            runtime_error(eval, line, "Loop control statement used outside of a loop");
        }
    }
    return 1;
}

#define VM_MAX_FRAME_BYTES 1024
#if defined(_MSC_VER)
#include <malloc.h>
#define VM_ALLOCA(n) _alloca(n)
#else
#define VM_ALLOCA(n) __builtin_alloca(n)
#endif



/* 숫자 두 개의 연산 (0 으로 나누기 등 오류가 될 수 있는 것은 0 을 돌려줘 일반 길로) */
static inline int vm_num_op(NovaTokenType op, double x, double y, NovaValue* res) {
    switch (op) {
        case TOK_PLUS:  *res = nova_val_number(x + y); return 1;
        case TOK_MINUS: *res = nova_val_number(x - y); return 1;
        case TOK_STAR:  *res = nova_val_number(x * y); return 1;
        case TOK_SLASH:   if (y == 0.0) return 0; *res = nova_val_number(x / y); return 1;
        case TOK_DSLASH:  if (y == 0.0) return 0; *res = nova_val_number(floor(x / y)); return 1;
        case TOK_PERCENT: if (y == 0.0) return 0; *res = nova_val_number(nova_mod(x, y)); return 1;
        case TOK_LT:  *res = nova_val_bool(x < y); return 1;
        case TOK_LTE: *res = nova_val_bool(x <= y); return 1;
        case TOK_GT:  *res = nova_val_bool(x > y); return 1;
        case TOK_GTE: *res = nova_val_bool(x >= y); return 1;
        case TOK_EQ:  *res = nova_val_bool(x == y); return 1;
        case TOK_NEQ: *res = nova_val_bool(x != y); return 1;
        default: return 0;
    }
}

static inline int vm_num_cmp(NovaTokenType op, double x, double y) {
    switch (op) {
        case TOK_LT:  return x < y;
        case TOK_LTE: return x <= y;
        case TOK_GT:  return x > y;
        case TOK_GTE: return x >= y;
        case TOK_EQ:  return x == y;
        default:      return x != y;
    }
}

/* 합친 이항 연산의 일반 처리 (피연산자 종류 · 값 종류 상관없이). 오류면 -1 */
static NOVA_NOINLINE int vm_do_binf(NovaEvaluator* eval, NovaEnv* env, const NovaChunk* c,
                                    const int32_t* ins, NovaValue* stack, int* spp) {
        NovaTokenType op = (NovaTokenType)ins[1];
        int line = ins[2];
        int ka = ins[3], kb = ins[5];
        int dst = ins[7];
        NovaValue bv, av;
        const NovaValue* bp;
        const NovaValue* ap;
        /* 스택 피연산자는 오른쪽이 위 */
        /* 왼쪽이 지역이면 오른쪽도 바로 읽는 피연산자다: 없는 변수 오류는 원래처럼 왼쪽 먼저 */
        if (ka == VM_K_LOCAL && !vm_load_slot(eval, env, ins[4], c->slot_exprs[ins[4]])) {
            vm_undefined_at(eval, c, ins[4], line);
            return -1;
        }
        if (kb == VM_K_STACK) { bv = stack[--*spp]; bp = &bv; }
        else if (kb == VM_K_CONST) { bv = nova_val_number(c->nums[ins[6]]); bp = &bv; }
        else {
            bv.kind = VAL_NONE;
            bp = vm_load_slot(eval, env, ins[6], c->slot_exprs[ins[6]]);
            if (!bp) { vm_undefined_at(eval, c, ins[6], line); return -1; }
        }
        if (ka == VM_K_STACK) { av = stack[--*spp]; ap = &av; }
        else if (ka == VM_K_CONST) { av = nova_val_number(c->nums[ins[4]]); ap = &av; }
        else {
            av.kind = VAL_NONE;
            ap = vm_load_slot(eval, env, ins[4], c->slot_exprs[ins[4]]);
            if (!ap) {
                nova_free_value(&bv);
                vm_undefined_at(eval, c, ins[4], line);
                return -1;
            }
        }
        NovaValue res = nova_val_none();
        int done_fast = 0;
        if (ap->kind == VAL_NUMBER && bp->kind == VAL_NUMBER) {
            double x = ap->as.number_val, y = bp->as.number_val;
            done_fast = 1;
            switch (op) {
                case TOK_PLUS:  res = nova_val_number(x + y); break;
                case TOK_MINUS: res = nova_val_number(x - y); break;
                case TOK_STAR:  res = nova_val_number(x * y); break;
                case TOK_SLASH:   if (y != 0.0) res = nova_val_number(x / y); else done_fast = 0; break;
                case TOK_DSLASH:  if (y != 0.0) res = nova_val_number(floor(x / y)); else done_fast = 0; break;
                case TOK_PERCENT: if (y != 0.0) res = nova_val_number(nova_mod(x, y)); else done_fast = 0; break;
                case TOK_LT:  res = nova_val_bool(x < y); break;
                case TOK_LTE: res = nova_val_bool(x <= y); break;
                case TOK_GT:  res = nova_val_bool(x > y); break;
                case TOK_GTE: res = nova_val_bool(x >= y); break;
                case TOK_EQ:  res = nova_val_bool(x == y); break;
                case TOK_NEQ: res = nova_val_bool(x != y); break;
                default: done_fast = 0; break;
            }
        }
        if (!done_fast) {
            /* 원래 실행기의 느린 길: 왼쪽은 가져가는 값, 오른쪽은 빌린 값 */
            NovaValue left = ka == VM_K_LOCAL ? nova_clone_value(*ap) : av;
            NovaValue right_tmp = bv;
            res = eval_binary_slow(eval, line, op, left, bp, &right_tmp);
            if (eval->had_error) {
                nova_free_value(&res);
                return -1;
            }
        }
        if (dst < 0) {
            stack[(*spp)++] = res;
        } else if (res.kind == VAL_NUMBER && env->name_lens[dst] >= 0 &&
                   env->values[dst].kind == VAL_NUMBER) {
            env->values[dst].as.number_val = res.as.number_val;
        } else {
            vm_store_slot(env, c, dst, &res);
        }
        return 1;
}

/* 합친 비교 + 점프의 일반 처리: 참 1, 거짓 0, 오류 -1 */
static NOVA_NOINLINE int vm_do_cmpj(NovaEvaluator* eval, NovaEnv* env, const NovaChunk* c,
                                    const int32_t* ins, NovaValue* stack, int* spp) {
        NovaTokenType op = (NovaTokenType)ins[1];
        int line = ins[2];
        int ka = ins[3], kb = ins[5];
        NovaValue bv, av;
        const NovaValue* bp;
        const NovaValue* ap;
        /* 왼쪽이 지역이면 오른쪽도 바로 읽는 피연산자다: 없는 변수 오류는 원래처럼 왼쪽 먼저 */
        if (ka == VM_K_LOCAL && !vm_load_slot(eval, env, ins[4], c->slot_exprs[ins[4]])) {
            vm_undefined_at(eval, c, ins[4], line);
            return -1;
        }
        if (kb == VM_K_STACK) { bv = stack[--*spp]; bp = &bv; }
        else if (kb == VM_K_CONST) { bv = nova_val_number(c->nums[ins[6]]); bp = &bv; }
        else {
            bv.kind = VAL_NONE;
            bp = vm_load_slot(eval, env, ins[6], c->slot_exprs[ins[6]]);
            if (!bp) { vm_undefined_at(eval, c, ins[6], line); return -1; }
        }
        if (ka == VM_K_STACK) { av = stack[--*spp]; ap = &av; }
        else if (ka == VM_K_CONST) { av = nova_val_number(c->nums[ins[4]]); ap = &av; }
        else {
            av.kind = VAL_NONE;
            ap = vm_load_slot(eval, env, ins[4], c->slot_exprs[ins[4]]);
            if (!ap) {
                nova_free_value(&bv);
                vm_undefined_at(eval, c, ins[4], line);
                return -1;
            }
        }
        int truth;
        if (ap->kind == VAL_NUMBER && bp->kind == VAL_NUMBER) {
            double x = ap->as.number_val, y = bp->as.number_val;
            switch (op) {
                case TOK_LT:  truth = x < y; break;
                case TOK_LTE: truth = x <= y; break;
                case TOK_GT:  truth = x > y; break;
                case TOK_GTE: truth = x >= y; break;
                case TOK_EQ:  truth = x == y; break;
                default:      truth = x != y; break;
            }
        } else {
            NovaValue left = ka == VM_K_LOCAL ? nova_clone_value(*ap) : av;
            NovaValue right_tmp = bv;
            NovaValue r = eval_binary_slow(eval, line, op, left, bp, &right_tmp);
            truth = is_truthy(r);
            nova_free_value(&r);
            if (eval->had_error) return -1;
        }
        return truth;
}

/* 지역 칸의 숫자 (대입된 칸이고 숫자일 때만) */
#define VM_SLOT_NUM(slot, out) (env->name_lens[(slot)] >= 0 && env->values[(slot)].kind == VAL_NUMBER && \
                                 ((out) = env->values[(slot)].as.number_val, 1))

/* 합친 연산 결과 넣기: dst < 0 이면 스택, 아니면 지역 칸 */
#define VM_BINF_STORE(res) do { \
        int dst_ = code[pc + 7]; \
        pc += 8; \
        if (dst_ < 0) stack[sp++] = (res); \
        else if (env->name_lens[dst_] >= 0 && env->values[dst_].kind == VAL_NUMBER) env->values[dst_] = (res); \
        else vm_store_slot(env, c, dst_, &(res)); \
    } while (0)


/* x += 값 의 일반 길 (숫자끼리 · 문자열 덧붙이기가 아닐 때). rhs 를 가져간다. 오류면 0 */
static NOVA_NOINLINE int vm_do_compound(NovaEvaluator* eval, NovaEnv* env, const NovaChunk* c,
                                        int slot, NovaTokenType op, int line, NovaValue rhs) {
    /* 나머지는 원래 실행기 exec_assign 의 일반 길과 같게 */
    NovaValue cur;
    if (!env_get_in_eval(eval, env, c->slot_names[slot], c->slot_lens[slot], &cur)) {
        runtime_error(eval, line, "Cannot compound-assign to undefined variable");
        nova_free_value(&rhs);
        return 0;
    }
    NovaValue combined = nova_val_none();
    if (op == TOK_PLUS_EQ) {
        if (cur.kind == VAL_NUMBER && rhs.kind == VAL_NUMBER) {
            combined = nova_val_number(cur.as.number_val + rhs.as.number_val);
        } else if (cur.kind == VAL_STRING && rhs.kind == VAL_STRING) {
            combined = string_concat_val(cur.as.string_val.chars, cur.as.string_val.length,
                                         rhs.as.string_val.chars, rhs.as.string_val.length);
            if (combined.kind != VAL_STRING) {
                runtime_error(eval, line, "Failed to concatenate strings in '+='");
            }
        } else if (cur.kind == VAL_LIST && rhs.kind == VAL_LIST) {
            NovaList* joined = list_concat_new(cur.as.list_val, rhs.as.list_val);
            if (!joined) {
                runtime_error(eval, line, "Failed to concatenate lists in '+='");
            } else {
                combined = nova_val_list_take(joined);
            }
        } else {
            runtime_error(eval, line, "Unsupported compound assignment types for '+='");
        }
    } else {
        eval_numeric_compound(eval, op, cur, rhs, line, &combined);
    }
    nova_free_value(&cur);
    nova_free_value(&rhs);
    if (eval->had_error) {
        nova_free_value(&combined);
        return 0;
    }
    vm_store_slot(env, c, slot, &combined);
    return 1;
}

/* 클래스(인자...) : full[0] 은 클래스 자리, full[1..argc] 는 인자. 결과는 객체 (오류면 None) */
/* 내장 함수의 드문 길 (섞인 값 · 오류): 계산해 둔 인자로 원래 함수를 그대로 부른다 */
static NOVA_NOINLINE NovaValue vm_builtin_slow(NovaEvaluator* eval, NovaEnv* env, const NovaExpr* e,
                                               NovaValue* args, int argc) {
    NovaExpr nodes[4];
    NovaExpr* ptrs[4];
    memset(nodes, 0, sizeof(NovaExpr) * (size_t)argc);
    for (int i = 0; i < argc; i++) {
        nodes[i].kind = EXPR_RUNTIME_VALUE;
        nodes[i].line = e->as.call.args[i] ? e->as.call.args[i]->line : e->line;
        nodes[i].ref_count = 1;
        nodes[i].as.runtime_value = &args[i];
        ptrs[i] = &nodes[i];
    }
    NovaExpr call = *e;
    call.as.call.args = ptrs;
    call.as.call.arg_names = NULL;
    call.as.call.arg_name_lengths = NULL;
    call.as.call.arg_expansions = NULL;
    return eval_call(eval, env, &call);
}

static NOVA_NOINLINE NovaValue vm_to_str(NovaEvaluator* eval, const NovaValue* v, int line) {
    int n = 0;
    char* s = value_to_cstr_alloc(*v, &n);
    NovaValue r = nova_val_none();
    if (!s) {
        runtime_error(eval, line, "str() failed to convert value");
        return r;
    }
    r.kind = VAL_STRING;
    r.as.string_val.chars = s;
    r.as.string_val.length = n;
    return r;
}

/* args[0..argc) 를 읽어 계산하고 놓은 뒤 결과를 args[0] 에 둔다 */
static inline void vm_do_builtin(NovaEvaluator* eval, NovaEnv* env, int id, const NovaExpr* e,
                                 NovaValue* args, int argc) {
    NovaValue r = nova_val_none();
    int ok = 0;
    if (args[0].kind == VAL_NUMBER) {
        double x = args[0].as.number_val;
        switch (id) {
            case VM_B_ABS: r = nova_val_number(fabs(x)); ok = 1; break;
            case VM_B_FLOOR: r = nova_val_number(floor(x)); ok = 1; break;
            case VM_B_CEIL: r = nova_val_number(ceil(x)); ok = 1; break;
            case VM_B_ROUND:
                if (argc == 1 || args[1].kind == VAL_NUMBER) {
                    r = nova_val_number(round_digits(x, argc == 2 ? args[1].as.number_val : 0));
                    ok = 1;
                }
                break;
            case VM_B_MIN: case VM_B_MAX: {
                int at = argc >= 2 ? number_extreme(args, argc, id == VM_B_MAX) : -1;
                if (at >= 0) {
                    r = args[at];
                    ok = 1;
                }
                break;
            }
            default: break;
        }
    } else if (args[0].kind == VAL_LIST && argc == 1 && args[0].as.list_val && args[0].as.list_val->ref_count > 0) {
        const NovaList* l = args[0].as.list_val;
        if (id == VM_B_LEN) {
            r = nova_val_number((double)l->count);
            ok = 1;
        } else if (id == VM_B_MIN || id == VM_B_MAX) {
            int at = number_extreme(l->items, l->count, id == VM_B_MAX);
            if (at >= 0) {
                r = l->items[at];
                ok = 1;
            }
        }
    }
    if (!ok) r = id == VM_B_STR ? vm_to_str(eval, &args[0], e->line) : vm_builtin_slow(eval, env, e, args, argc);
    for (int i = 0; i < argc; i++) nova_free_value(&args[i]);
    args[0] = r;
}

/* push 대상 (변수 · 변수.속성) 이 지금 담고 있는 리스트의 칸. 리스트가 아니거나 찾을 수 없으면 NULL */
static inline NovaValue* vm_push_slot(NovaEvaluator* eval, NovaEnv* env, int slot, const NovaExpr* t) {
    NovaExpr* var = t->kind == EXPR_GET_PROP ? t->as.prop.target : (NovaExpr*)t;
    NovaValue* v = slot >= 0 && env->name_lens[slot] >= 0 ? &env->values[slot]
                                                          : (NovaValue*)env_lookup_var_cached(eval, env, var);
    if (v && t->kind == EXPR_GET_PROP) {
        if (v->kind != VAL_INSTANCE || !v->as.instance_val) return NULL;
        NovaInstance* inst = v->as.instance_val;
        int at = instance_find_prop_hinted(inst, t->as.prop.name_start, t->as.prop.name_length,
                                           &((NovaExpr*)t)->as.prop.prop_hint);
        v = at >= 0 ? &inst->prop_values[at] : NULL;
    }
    return v && v->kind == VAL_LIST && v->as.list_val && v->as.list_val->ref_count > 0 ? v : NULL;
}

/* at[0] = 처음에 본 리스트 (붙잡은 것), at[1] = 값 */
static NOVA_NOINLINE void vm_do_push(NovaEvaluator* eval, NovaEnv* env, int slot, const NovaExpr* t,
                                     NovaValue* at, int line) {
    /* 이름으로 찾은 변수 자체는 (global · nonlocal 규칙) 원래 길로 */
    NovaValue* v = (slot >= 0 && env->name_lens[slot] >= 0) || t->kind == EXPR_GET_PROP
                       ? vm_push_slot(eval, env, slot, t) : NULL;
    if (v && v->as.list_val == at[0].as.list_val) {
        nova_free_value(&at[0]);
        if (!container_detach(v)) {
            runtime_error(eval, line, "Out of memory detaching shared value");
        } else {
            NovaList* l = v->as.list_val;
            if (l->count < l->capacity) {
                l->items[l->count++] = at[1]; /* 값은 우리 것이니 그대로 넘긴다 */
                at[1] = nova_val_none();
            } else if (!nova_list_append(l, at[1])) {
                runtime_error(eval, line, "Out of memory pushing to list");
            }
        }
    } else if (cow_prepare_target(eval, env, t, &at[0], line)) {
        if (!nova_list_append(at[0].as.list_val, at[1])) runtime_error(eval, line, "Out of memory pushing to list");
    }
    nova_free_value(&at[1]);
    nova_free_value(&at[0]);
}

static NOVA_NOINLINE NovaValue vm_do_construct(NovaEvaluator* eval, NovaValue callee, int argc,
                                               NovaValue* full, int line) {
    NovaValue r;
    /* 클래스(...) : 객체를 만들고 init 을 바로 부른다 (call_value_kw_impl 의 클래스 길과 같음) */
    NovaClass* cls = callee.as.class_val;
    const NovaClass* owner = cls;
    const NovaStmt* init_decl = class_find_method_owner(cls, "init", 4, &owner);
    NovaValue inst = make_instance_value(cls);
    if (inst.kind != VAL_INSTANCE) {
        runtime_error(eval, line, "Out of memory creating class instance");
        r = nova_val_none();
    } else if (init_decl) {
        NovaValue fn_val;
        memset(&fn_val, 0, sizeof fn_val);
        fn_val.kind = VAL_FUNC;
        fn_val.as.func_val.decl = init_decl;
        fn_val.as.func_val.closure = owner->closure ? owner->closure : eval->globals;
        /* 스택에서 클래스 자리에 self 를 넣어 [self, 인자...] 를 만든다 (클래스 값은 따로 붙잡아 둠) */
        full[0] = nova_clone_value(inst);
        NovaValue init_ret;
        if (!vm_fast_call(eval, &fn_val, 1, full, argc + 1, line, &init_ret)) {
            init_ret = call_value_checked(eval, fn_val, argc + 1, full, full, NULL, NULL, line);
        }
        nova_free_value(&init_ret);
        if (cls->prop_guess != inst.as.instance_val->prop_count && inst.as.instance_val->prop_count <= 64) {
            cls->prop_guess = inst.as.instance_val->prop_count;
        }
        nova_free_value(&full[0]);
        full[0] = callee; /* 아래에서 같이 놓는다 */
        if (eval->had_error) {
            nova_free_value(&inst);
            r = nova_val_none();
        } else {
            r = inst;
        }
    } else if (argc > 0) {
        nova_free_value(&inst);
        runtime_error(eval, line, "Class has no 'init' method to accept arguments");
        r = nova_val_none();
    } else {
        r = inst;
    }
    return r;
}

/* 지역[상수 · 지역] 읽기. 오류면 0 (*out 은 None 또는 해제할 것 없는 값) */
static NOVA_NOINLINE int vm_do_index_l(NovaEvaluator* eval, NovaEnv* env, const NovaChunk* c,
                                       const int32_t* ins, NovaValue* out) {
    int slot = ins[1];
    int ki = ins[2], iv = ins[3], line = ins[4];
    if (env->name_lens[slot] < 0) {
        /* 숨은 칸: 이름으로 읽은 값으로 (드묾) */
        const NovaValue* tv = vm_load_slot(eval, env, slot, c->slot_exprs[slot]);
        if (!tv) {
            vm_undefined_at(eval, c, slot, line);
            return 0;
        }
        NovaValue tcopy = nova_clone_value(*tv);
        NovaValue key = ki == VM_K_STR ? c->strs[iv]
                      : ki == VM_K_CONST ? nova_val_number(c->nums[iv]) : nova_val_none();
        if (ki == VM_K_LOCAL) {
            const NovaValue* kv = vm_load_slot(eval, env, iv, c->slot_exprs[iv]);
            if (!kv) {
                nova_free_value(&tcopy);
                vm_undefined_at(eval, c, iv, line);
                return 0;
            }
            key = *kv;
        }
        *out = index_get_value(eval, &tcopy, key, line);
        nova_free_value(&tcopy);
                            if (eval->had_error) return 0;
        return 1;
    }
    const NovaValue* tv = &env->values[slot];
    NovaValue key;
    if (ki == VM_K_STR) key = c->strs[iv];
    else if (ki == VM_K_CONST) key = nova_val_number(c->nums[iv]);
    else {
        const NovaValue* kv = vm_load_slot(eval, env, iv, c->slot_exprs[iv]);
        if (!kv) {
            vm_undefined_at(eval, c, iv, line);
            return 0;
        }
        key = *kv;
    }
    if (tv->kind == VAL_LIST && key.kind == VAL_NUMBER && tv->as.list_val && tv->as.list_val->ref_count > 0) {
        long at = 0;
        if (!resolve_index(tv->as.list_val->count, key.as.number_val, &at)) {
            runtime_error(eval, line, "List index out of range");
            return 0;
        }
        *out = nova_clone_value(tv->as.list_val->items[at]);
    } else if (tv->kind == VAL_DICT && tv->as.dict_val) {
        NovaValue* hit = nova_dict_get(tv->as.dict_val, key);
        if (hit) {
            *out = nova_clone_value(*hit);
        } else {
            *out = index_get_value(eval, tv, key, line); /* 오류 메시지 */
            if (eval->had_error) return 0;
        }
    } else {
        *out = index_get_value(eval, tv, key, line);
        if (eval->had_error) return 0;
    }
                    return 1;
}

/* 지역[상수 · 지역] = 값. rhs 를 가져간다. 오류면 0 */
static NOVA_NOINLINE int vm_do_index_set_l(NovaEvaluator* eval, NovaEnv* env, const NovaChunk* c,
                                           const int32_t* ins, NovaValue rhs) {
    int slot = ins[1];
    int ki = ins[2], iv = ins[3];
    const NovaStmt* st = (const NovaStmt*)c->ptrs[ins[4]];
    NovaValue key;
    if (ki == VM_K_STR) key = c->strs[iv];
    else if (ki == VM_K_CONST) key = nova_val_number(c->nums[iv]);
    else {
        const NovaValue* kv = vm_load_slot(eval, env, iv, c->slot_exprs[iv]);
        if (!kv) {
            nova_free_value(&rhs);
            vm_undefined_at(eval, c, iv, st->line);
            return 0;
        }
        key = *kv;
    }
    if (env->name_lens[slot] >= 0) {
        NovaValue* tv = &env->values[slot];
        if (tv->kind == VAL_DICT && tv->as.dict_val && nova_dict_key_ok(key)) {
            if (!container_detach(tv)) {
                nova_free_value(&rhs);
                runtime_error(eval, st->line, "Out of memory detaching shared value");
                return 0;
            }
            int ok = nova_dict_set(tv->as.dict_val, key, rhs);
            nova_free_value(&rhs);
            if (!ok) {
                runtime_error(eval, st->line, "Out of memory in dict");
                return 0;
            }
            return 1;
        }
        if (tv->kind == VAL_LIST && tv->as.list_val && tv->as.list_val->ref_count > 0 &&
            key.kind == VAL_NUMBER) {
            long at = 0;
            if (resolve_index(tv->as.list_val->count, key.as.number_val, &at)) {
                if (!container_detach(tv)) {
                    nova_free_value(&rhs);
                    runtime_error(eval, st->line, "Out of memory detaching shared value");
                    return 0;
                }
                NovaValue old = tv->as.list_val->items[at];
                tv->as.list_val->items[at] = rhs;
                nova_free_value(&old);
                return 1;
            }
        }
    }
    /* 그 밖 (숨은 칸 · 오류 · 다른 종류): 원래 규칙대로 */
    const NovaValue* tv = vm_load_slot(eval, env, slot, c->slot_exprs[slot]);
    if (!tv) {
        nova_free_value(&rhs);
        vm_undefined_at(eval, c, slot, st->line);
        return 0;
    }
    index_assign_computed(eval, env, st, nova_clone_value(*tv), nova_clone_value(key), rhs);
    if (eval->had_error) return 0;
    return 1;
}

/* -x · +x · ~x · not x */
static NOVA_NOINLINE int vm_do_unary(NovaEvaluator* eval, const int32_t* ins, NovaValue* stack, int* spp) {
    NovaTokenType op = (NovaTokenType)ins[1];
    int line = ins[2];
    NovaValue right = stack[(*spp) - 1];
    NovaValue res = nova_val_none();
    if (op == TOK_NOT) {
        res = nova_val_bool(!is_truthy(right));
    } else if (op == TOK_MINUS) {
        if (right.kind == VAL_NUMBER) res = nova_val_number(-right.as.number_val);
        else runtime_error(eval, line, "Unary '-' requires a number");
    } else if (op == TOK_TILDE) {
        if (right.kind == VAL_NUMBER && double_fits_i64(right.as.number_val))
            res = nova_val_number((double)(~(long long)right.as.number_val));
        else if (right.kind == VAL_NUMBER) runtime_error(eval, line, "Bitwise operand is too large");
        else runtime_error(eval, line, "Unary '~' requires a number");
    } else if (op == TOK_PLUS) {
        if (right.kind == VAL_NUMBER) res = nova_val_number(+right.as.number_val);
        else runtime_error(eval, line, "Unary '+' requires a number");
    }
    nova_free_value(&stack[(*spp) - 1]);
    stack[(*spp) - 1] = res;
    if (eval->had_error) return 0;
    return 1;
}

/* for i in range(...) 준비 */
static NOVA_NOINLINE int vm_do_range_prep(NovaEvaluator* eval, const int32_t* ins, NovaValue* stack, int* spp, double* temps) {
    int argc = ins[1];
    double* t = &temps[ins[2] * 3];
    int line = ins[3];
    double a[3] = {0, 0, 1};
    int bad = 0;
    for (int i = 0; i < argc; i++) {
        NovaValue v = stack[(*spp) - argc + i];
        if (v.kind != VAL_NUMBER || !isfinite(v.as.number_val)) bad = 1;
        else a[i] = trunc(v.as.number_val);
    }
    for (int i = 0; i < argc; i++) nova_free_value(&stack[(*spp) - argc + i]);
    (*spp) -= argc;
    if (bad) {
        runtime_error(eval, line, "range() arguments must be finite numbers");
        return 0;
    }
    t[0] = argc == 1 ? 0 : a[0];
    t[1] = argc == 1 ? a[0] : a[1];
    t[2] = argc == 3 ? a[2] : 1;
    if (t[2] == 0) {
        runtime_error(eval, line, "range() step argument must not be zero");
        return 0;
    }
    return 1;
}

/* for x in 값 준비 */
static NOVA_NOINLINE int vm_do_iter_prep(NovaEvaluator* eval, const int32_t* ins, NovaValue* stack, int* spp, VmIter* iters) {
    VmIter* it = &iters[ins[1]];
    int line = ins[2];
    NovaValue v = stack[--(*spp)];
    if (v.kind == VAL_DICT && v.as.dict_val) {
        NovaDict* d = v.as.dict_val;
        NovaList* ks = nova_list_new(d->count > 0 ? d->count : 1);
        for (int i = 0; ks && i < d->count; i++) nova_list_append(ks, d->keys[i]);
        nova_free_value(&v);
        if (!ks) {
            runtime_error(eval, line, "Out of memory iterating dict");
            return 0;
        }
        v = nova_val_list_take(ks);
    }
    if (v.kind == VAL_LIST) {
        if (!v.as.list_val || v.as.list_val->ref_count <= 0) {
            nova_free_value(&v);
            runtime_error(eval, line, "Invalid list in for loop");
            return 0;
        }
    } else if (v.kind != VAL_STRING) {
        nova_free_value(&v);
        runtime_error(eval, line, "for loop requires a list, dict or string");
        return 0;
    }
    nova_free_value(&it->value);
    it->value = v;
    it->pos = 0;
    return 1;
}

/* [a, b, ...] */
static NOVA_NOINLINE int vm_do_list(NovaEvaluator* eval, const int32_t* ins, NovaValue* stack, int* spp) {
    int n = ins[1];
    NovaList* list = nova_list_new(n > 0 ? n : 4);
    if (!list) {
        runtime_error(eval, ins[2], "Out of memory allocating list");
        return 0;
    }
    for (int i = 0; i < n; i++) {
        if (!nova_list_append(list, stack[(*spp) - n + i])) {
            nova_list_release(list);
            runtime_error(eval, ins[2], "Out of memory appending list element");
            return 0;
        }
    }
    for (int i = 0; i < n; i++) nova_free_value(&stack[(*spp) - n + i]);
    (*spp) -= n;
    stack[(*spp)++] = nova_val_list_take(list);
    return 1;
}

/* 다음 원소. 끝이면 0 */
static NOVA_NOINLINE int vm_iter_next(VmIter* it, NovaValue* elem) {
    if (it->value.kind == VAL_LIST) {
        NovaList* list = it->value.as.list_val;
        if (it->pos >= list->count) return 0;
        *elem = nova_clone_value(list->items[it->pos++]);
        return 1;
    }
    const char* chars = it->value.as.string_val.chars;
    int len = it->value.as.string_val.length;
    if (it->pos >= len) return 0;
    int cl = nova_utf8_char_len(chars, len, (int)it->pos);
    *elem = nova_val_string_n(chars ? chars + it->pos : "", cl);
    it->pos += cl;
    return 1;
}

/* 이름 모드의 반복 변수 대입 */
static NOVA_NOINLINE void vm_store_loop_name(NovaEvaluator* eval, NovaEnv* env, const NovaStmt* fs, NovaValue* elem) {
    NovaEnv* target = resolve_target_env_for_name(eval, env, fs->as.for_stmt.var_start, fs->as.for_stmt.var_length);
    env_set_local_take(target, fs->as.for_stmt.var_start, fs->as.for_stmt.var_length,
                       elem, (int*)&fs->as.for_stmt.slot_hint);
}

/* 함수 부르기: base[0] 은 부를 값, base[1..argc] 는 인자. 전부 놓고 결과를 base[0] 에 넣는다 */
static NOVA_NOINLINE void vm_do_call(NovaEvaluator* eval, NovaValue* base, int argc, int line) {
    NovaValue r;
    if (base[0].kind == VAL_CLASS && base[0].as.class_val) {
        r = vm_do_construct(eval, base[0], argc, base, line);
    } else {
        r = call_value_checked(eval, base[0], argc, base + 1, base + 1, NULL, NULL, line);
    }
    for (int i = 0; i <= argc; i++) nova_free_value(&base[i]);
    base[0] = r;
}

/* 메서드: base[0] 은 표시 (선언 · 클로저), base[1] 은 self, 그 뒤 인자. 결과를 base[0] 에 */
static NOVA_NOINLINE void vm_do_method_slow(NovaEvaluator* eval, NovaValue* base, int argc, int line) {
    NovaValue fn_val = base[0];
    fn_val.kind = VAL_FUNC;
    NovaValue keep_self = nova_clone_value(base[1]);
    NovaValue r = call_value_checked(eval, fn_val, argc + 1, base + 1, base + 1, NULL, NULL, line);
    for (int i = 1; i <= argc + 1; i++) nova_free_value(&base[i]);
    nova_free_value(&keep_self);
    base[0] = r;
}

/* 명령 나누기: GCC · Clang 은 명령마다 바로 다음 명령으로 점프 (분기 예측이 잘 맞아 빠름), 그 외에는 switch */
#if (defined(__GNUC__) || defined(__clang__)) && !defined(NOVA_VM_SWITCH)
#define VM_THREADED 1
#define VM_SWITCH goto *vm_labels[code[pc]];
#define VM_CASE(op) L_##op
#define VM_DEFAULT L_BAD
#define VM_NEXT goto *vm_labels[code[pc]]
#else
#define VM_SWITCH switch ((NovaOp)code[pc])
#define VM_CASE(op) case op
#define VM_DEFAULT default
#define VM_NEXT continue
#endif

static NovaExecResult vm_run(NovaEvaluator* eval, NovaEnv* env, const NovaChunk* c) {
    /* 버퍼는 이 함수가 쓰는 만큼만 잡는다 (재귀가 깊어질 수 있어서 C 스택을 아낀다). 아주 크면 힙 */
    size_t stack_bytes = sizeof(NovaValue) * (size_t)(c->max_stack > 0 ? c->max_stack : 1);
    size_t temps_bytes = sizeof(double) * 3 * (size_t)c->range_temps;
    size_t iters_bytes = sizeof(VmIter) * (size_t)c->iters;
    size_t total_bytes = stack_bytes + temps_bytes + iters_bytes;
    char* heap_buf = total_bytes > VM_MAX_FRAME_BYTES ? (char*)malloc(total_bytes) : NULL;
    char* buf = total_bytes > VM_MAX_FRAME_BYTES ? heap_buf : (char*)VM_ALLOCA(total_bytes);
    NovaValue* stack = (NovaValue*)(void*)buf;
    VmIter* iters = (VmIter*)(void*)(buf ? buf + stack_bytes : NULL);
    double* temps = (double*)(void*)(buf ? buf + stack_bytes + iters_bytes : NULL);
    NovaExecResult result = exec_normal(nova_val_none());

    if (!buf) {
        runtime_error(eval, eval->current_line, "Out of memory running function");
        return result;
    }
    for (int i = 0; i < c->iters; i++) iters[i].value = nova_val_none();

#ifdef VM_THREADED
    static void* const vm_labels[] = {&&L_OP_STEP, &&L_OP_NUM, &&L_OP_STR, &&L_OP_TRUE, &&L_OP_FALSE, &&L_OP_NONE, &&L_OP_LOAD_LOCAL, &&L_OP_LOAD_NAME, &&L_OP_STORE_LOCAL, &&L_OP_COMPOUND, &&L_OP_POP, &&L_OP_UNARY, &&L_OP_JUMP, &&L_OP_JUMP_IF_FALSE, &&L_OP_AND, &&L_OP_OR, &&L_OP_RETURN, &&L_OP_RETURN_NONE, &&L_OP_EVAL, &&L_OP_EXEC, &&L_OP_CALL, &&L_OP_INDEX, &&L_OP_LIST, &&L_OP_RANGE_PREP, &&L_OP_RANGE_NEXT, &&L_OP_ITER_PREP, &&L_OP_ITER_NEXT, &&L_OP_ITER_END, &&L_OP_BINF, &&L_OP_CMPJ, &&L_OP_BINF_LL, &&L_OP_BINF_LK, &&L_OP_BINF_SK, &&L_OP_BINF_SS, &&L_OP_CMPJ_LL, &&L_OP_CMPJ_LK, &&L_OP_CMPJT_LL, &&L_OP_CMPJT_LK, &&L_OP_STEP2, &&L_OP_ASSIGN_NAME, &&L_OP_RANGE_NEXT_NAME, &&L_OP_ITER_NEXT_NAME, &&L_OP_HALT, &&L_OP_INDEX_SET, &&L_OP_PROP_SET, &&L_OP_GETPROP, &&L_OP_METHOD_CHECK, &&L_OP_CALL_METHOD, &&L_OP_INDEX_L, &&L_OP_INDEX_SET_L, &&L_OP_CHECK_LOCAL, &&L_OP_BUILTIN, &&L_OP_LEN_VAR, &&L_OP_PUSH_CHECK, &&L_OP_PUSH, &&L_OP_LOAD_FN, &&L_OP_CALL_FN, &&L_BAD};
#endif
    int sp = 0;
    int pc = 0;
    const int32_t* code = c->code;
    for (;;) {
        VM_SWITCH {
            VM_CASE(OP_STEP):
                eval->current_line = code[pc + 1];
                if (eval->max_steps > 0 && ++eval->steps > eval->max_steps) {
                    if (!eval->aborted) {
                        eval->aborted = 1;
                        runtime_error(eval, code[pc + 1], "Step limit exceeded (possible infinite loop)");
                    }
                    eval->had_error = 1;
                    goto fail;
                }
                pc += 2;
                VM_NEXT;
            VM_CASE(OP_NUM):
                stack[sp++] = nova_val_number(c->nums[code[pc + 1]]);
                pc += 2;
                VM_NEXT;
            VM_CASE(OP_STR):
                stack[sp] = nova_clone_value(c->strs[code[pc + 1]]);
                if (stack[sp].kind != VAL_STRING) {
                    runtime_error(eval, eval->current_line, "Out of memory copying string");
                    goto fail;
                }
                sp++;
                pc += 2;
                VM_NEXT;
            VM_CASE(OP_TRUE):
                stack[sp++] = nova_val_bool(1);
                pc++;
                VM_NEXT;
            VM_CASE(OP_FALSE):
                stack[sp++] = nova_val_bool(0);
                pc++;
                VM_NEXT;
            VM_CASE(OP_NONE):
                stack[sp++] = nova_val_none();
                pc++;
                VM_NEXT;
            VM_CASE(OP_LOAD_LOCAL): {
                int slot = code[pc + 1];
                const NovaValue* v = vm_load_slot(eval, env, slot, c->slot_exprs[slot]);
                if (!v) {
                    vm_undefined_at(eval, c, slot, code[pc + 2]);
                    goto fail;
                }
                stack[sp++] = v->kind == VAL_NUMBER ? *v : nova_clone_value(*v);
                pc += 3;
                VM_NEXT;
            }
            VM_CASE(OP_BINF):
                if (vm_do_binf(eval, env, c, code + pc, stack, &sp) < 0) goto fail;
                pc += 8;
                VM_NEXT;
            VM_CASE(OP_BINF_LL): {
                double x, y;
                NovaValue res;
                if (VM_SLOT_NUM(code[pc + 4], x) && VM_SLOT_NUM(code[pc + 6], y) &&
                    vm_num_op((NovaTokenType)code[pc + 1], x, y, &res)) {
                    VM_BINF_STORE(res);
                    VM_NEXT;
                }
                if (vm_do_binf(eval, env, c, code + pc, stack, &sp) < 0) goto fail;
                pc += 8;
                VM_NEXT;
            }
            VM_CASE(OP_BINF_LK): {
                double x;
                NovaValue res;
                if (VM_SLOT_NUM(code[pc + 4], x) &&
                    vm_num_op((NovaTokenType)code[pc + 1], x, c->nums[code[pc + 6]], &res)) {
                    VM_BINF_STORE(res);
                    VM_NEXT;
                }
                if (vm_do_binf(eval, env, c, code + pc, stack, &sp) < 0) goto fail;
                pc += 8;
                VM_NEXT;
            }
            VM_CASE(OP_BINF_SK): {
                NovaValue res;
                if (stack[sp - 1].kind == VAL_NUMBER &&
                    vm_num_op((NovaTokenType)code[pc + 1], stack[sp - 1].as.number_val, c->nums[code[pc + 6]], &res)) {
                    sp--;
                    VM_BINF_STORE(res);
                    VM_NEXT;
                }
                if (vm_do_binf(eval, env, c, code + pc, stack, &sp) < 0) goto fail;
                pc += 8;
                VM_NEXT;
            }
            VM_CASE(OP_BINF_SS): {
                NovaValue res;
                if (stack[sp - 1].kind == VAL_NUMBER && stack[sp - 2].kind == VAL_NUMBER &&
                    vm_num_op((NovaTokenType)code[pc + 1], stack[sp - 2].as.number_val, stack[sp - 1].as.number_val, &res)) {
                    sp -= 2;
                    VM_BINF_STORE(res);
                    VM_NEXT;
                }
                if (vm_do_binf(eval, env, c, code + pc, stack, &sp) < 0) goto fail;
                pc += 8;
                VM_NEXT;
            }
            VM_CASE(OP_CMPJ): {
                int t = vm_do_cmpj(eval, env, c, code + pc, stack, &sp);
                if (t < 0) goto fail;
                pc = t ? pc + 8 : code[pc + 7];
                VM_NEXT;
            }
            VM_CASE(OP_CMPJ_LL): {
                double x, y;
                int t;
                if (VM_SLOT_NUM(code[pc + 4], x) && VM_SLOT_NUM(code[pc + 6], y)) {
                    t = vm_num_cmp((NovaTokenType)code[pc + 1], x, y);
                } else if ((t = vm_do_cmpj(eval, env, c, code + pc, stack, &sp)) < 0) {
                    goto fail;
                }
                pc = t ? pc + 8 : code[pc + 7];
                VM_NEXT;
            }
            VM_CASE(OP_CMPJ_LK): {
                double x;
                int t;
                if (VM_SLOT_NUM(code[pc + 4], x)) {
                    t = vm_num_cmp((NovaTokenType)code[pc + 1], x, c->nums[code[pc + 6]]);
                } else if ((t = vm_do_cmpj(eval, env, c, code + pc, stack, &sp)) < 0) {
                    goto fail;
                }
                pc = t ? pc + 8 : code[pc + 7];
                VM_NEXT;
            }
            VM_CASE(OP_CMPJT_LL): {
                double x, y;
                int t;
                if (VM_SLOT_NUM(code[pc + 4], x) && VM_SLOT_NUM(code[pc + 6], y)) {
                    t = vm_num_cmp((NovaTokenType)code[pc + 1], x, y);
                } else if ((t = vm_do_cmpj(eval, env, c, code + pc, stack, &sp)) < 0) {
                    goto fail;
                }
                pc = t ? code[pc + 7] : pc + 8;
                VM_NEXT;
            }
            VM_CASE(OP_CMPJT_LK): {
                double x;
                int t;
                if (VM_SLOT_NUM(code[pc + 4], x)) {
                    t = vm_num_cmp((NovaTokenType)code[pc + 1], x, c->nums[code[pc + 6]]);
                } else if ((t = vm_do_cmpj(eval, env, c, code + pc, stack, &sp)) < 0) {
                    goto fail;
                }
                pc = t ? code[pc + 7] : pc + 8;
                VM_NEXT;
            }
            VM_CASE(OP_ASSIGN_NAME):
                assign_computed(eval, env, (const NovaStmt*)c->ptrs[code[pc + 1]], stack[--sp]);
                pc += 2;
                if (eval->had_error) goto fail;
                VM_NEXT;
            VM_CASE(OP_RANGE_NEXT_NAME): {
                double* t = &temps[code[pc + 1] * 3];
                double cur = t[0];
                if (!(t[2] > 0 ? cur < t[1] : cur > t[1])) {
                    pc = code[pc + 3];
                    VM_NEXT;
                }
                const NovaStmt* fs = (const NovaStmt*)c->ptrs[code[pc + 2]];
                NovaEnv* target = resolve_target_env_for_name(eval, env, fs->as.for_stmt.var_start,
                                                              fs->as.for_stmt.var_length);
                env_set_number_hint(target, fs->as.for_stmt.var_start, fs->as.for_stmt.var_length,
                                    (int*)&fs->as.for_stmt.slot_hint, cur);
                t[0] = cur + t[2];
                pc += 4;
                VM_NEXT;
            }
            VM_CASE(OP_ITER_NEXT_NAME):
                if (!vm_iter_next(&iters[code[pc + 1]], &stack[sp])) {
                    pc = code[pc + 3];
                    VM_NEXT;
                }
                vm_store_loop_name(eval, env, (const NovaStmt*)c->ptrs[code[pc + 2]], &stack[sp]);
                pc += 4;
                VM_NEXT;
            VM_CASE(OP_INDEX_SET): {
                NovaValue rhs = stack[--sp];
                NovaValue idx = stack[--sp];
                NovaValue target = stack[--sp];
                index_assign_computed(eval, env, (const NovaStmt*)c->ptrs[code[pc + 1]], target, idx, rhs);
                pc += 2;
                if (eval->had_error) goto fail;
                VM_NEXT;
            }
            VM_CASE(OP_PROP_SET): {
                NovaValue rhs = stack[--sp];
                NovaValue target = stack[--sp];
                const NovaStmt* ps = (const NovaStmt*)c->ptrs[code[pc + 1]];
                if (target.kind == VAL_INSTANCE && target.as.instance_val && ps->as.prop_assign.op == TOK_ASSIGN &&
                    target.as.instance_val->ref_count > 1) {
                    /* 가장 흔한 self.x = 값 */
                    NovaInstance* inst = target.as.instance_val;
                    const char* pn = ps->as.prop_assign.name_start;
                    int pl = ps->as.prop_assign.name_length, at = inst->prop_count;
                    int* hint = &((NovaStmt*)ps)->as.prop_assign.prop_hint;
                    if (NOVA_HINT_LOAD(hint) == at + 1 && inst->in_shape && at < inst->prop_capacity &&
                        at < inst->klass->shape_count && prop_name_eq(inst->klass->shape[at], pn, pl)) {
                        /* init 에서 늘 같은 순서로 만드는 속성: 이름이 겹칠 수 없으니 찾지 않고 바로 붙인다 */
                        inst->prop_names[at] = inst->klass->shape[at];
                        inst->prop_values[at] = rhs;
                        inst->prop_count = at + 1;
                        nova_free_value(&target);
                        pc += 2;
                        VM_NEXT;
                    }
                    int idx = instance_find_prop_hinted(inst, pn, pl, hint);
                    if (idx < 0) NOVA_HINT_STORE(hint, at + 1);
                    if (idx >= 0) {
                        NovaValue old = inst->prop_values[idx];
                        inst->prop_values[idx] = rhs;
                        if (old.kind != VAL_NUMBER) nova_free_value(&old);
                        nova_free_value(&target);
                        pc += 2;
                        VM_NEXT;
                    }
                }
                prop_assign_computed(eval, (const NovaStmt*)c->ptrs[code[pc + 1]], target, rhs);
                pc += 2;
                if (eval->had_error) goto fail;
                VM_NEXT;
            }
            VM_CASE(OP_GETPROP): {
                int slot = code[pc + 1];
                NovaExpr* pe = (NovaExpr*)c->ptrs[code[pc + 2]];
                const NovaValue* tv = slot >= 0 ? (env->name_lens[slot] >= 0 ? &env->values[slot] : NULL)
                                                : env_lookup_var_cached(eval, env, pe->as.prop.target);
                if (tv && tv->kind == VAL_INSTANCE && tv->as.instance_val) {
                    NovaInstance* inst = tv->as.instance_val;
                    int idx = instance_find_prop_hinted(inst, pe->as.prop.name_start, pe->as.prop.name_length,
                                                        &pe->as.prop.prop_hint);
                    if (idx >= 0) {
                        stack[sp++] = nova_clone_value(inst->prop_values[idx]);
                        pc += 3;
                        VM_NEXT;
                    }
                }
                /* 그 밖 (메서드 · 클래스 · dict · 오류): 원래 실행기 (대상은 변수라 다시 읽어도 같다) */
                stack[sp++] = eval_get_prop_expr(eval, env, pe);
                pc += 3;
                if (eval->had_error) goto fail;
                VM_NEXT;
            }
            VM_CASE(OP_METHOD_CHECK): {
                int slot = code[pc + 1];
                const NovaExpr* call = (const NovaExpr*)c->ptrs[code[pc + 2]];
                const NovaExpr* callee = call->as.call.callee;
                const NovaValue* tv = slot >= 0 ? (env->name_lens[slot] >= 0 ? &env->values[slot] : NULL)
                                                : env_lookup_var_cached(eval, env, callee->as.prop.target);
                if (tv && tv->kind == VAL_INSTANCE && tv->as.instance_val &&
                    instance_find_prop(tv->as.instance_val, callee->as.prop.name_start, callee->as.prop.name_length) < 0) {
                    const NovaClass* owner = tv->as.instance_val->klass;
                    const NovaStmt* m = class_find_method_owner(tv->as.instance_val->klass, callee->as.prop.name_start,
                                                                callee->as.prop.name_length, &owner);
                    if (m) {
                        /* 표시: None 값에 메서드 선언 · 클로저를 실어 둔다 (빌린 것, 해제 안 함).
                           self 를 붙잡고 있어서 객체 → 클래스 → 선언이 살아 있다 (call_instance_method_direct 와 같음) */
                        NovaValue mark = nova_val_none();
                        mark.as.func_val.decl = m;
                        mark.as.func_val.closure = owner && owner->closure ? owner->closure : eval->globals;
                        stack[sp++] = mark;
                        stack[sp++] = nova_clone_value(*tv);
                        pc += 4;
                        VM_NEXT;
                    }
                }
                pc = code[pc + 3];
                VM_NEXT;
            }
            VM_CASE(OP_CALL_METHOD): {
                int argc = code[pc + 1];
                NovaValue* base = &stack[sp - argc - 2];
                if (!vm_fast_call(eval, base, 1, base + 1, argc + 1, code[pc + 2], base)) {
                    vm_do_method_slow(eval, base, argc, code[pc + 2]);
                }
                sp -= argc + 1;
                pc += 3;
                if (eval->had_error) goto fail;
                VM_NEXT;
            }
            VM_CASE(OP_INDEX_L):
                if (!vm_do_index_l(eval, env, c, code + pc, &stack[sp])) goto fail;
                sp++;
                pc += 5;
                VM_NEXT;
            VM_CASE(OP_INDEX_SET_L):
                sp--;
                if (!vm_do_index_set_l(eval, env, c, code + pc, stack[sp])) goto fail;
                pc += 5;
                VM_NEXT;
            VM_CASE(OP_CHECK_LOCAL): {
                int slot = code[pc + 1];
                if (env->name_lens[slot] < 0 && !env_lookup_var_cached(eval, env, c->slot_exprs[slot])) {
                    vm_undefined_at(eval, c, slot, code[pc + 2]);
                    goto fail;
                }
                pc += 3;
                VM_NEXT;
            }
            VM_CASE(OP_HALT):
                result = exec_normal(nova_val_none());
                goto done;
            VM_CASE(OP_STEP2):
                eval->current_line = code[pc + 2];
                if (eval->max_steps > 0 && (eval->steps += 2) > eval->max_steps) {
                    /* 원래 실행기는 블록 · 첫 문장을 따로 센다: 어느 쪽에서 넘었는지에 따라 줄 번호 · 센 수를 맞춘다 */
                    int first_over = eval->steps - 1 > eval->max_steps;
                    if (first_over) eval->steps--;
                    if (!eval->aborted) {
                        eval->aborted = 1;
                        eval->current_line = first_over ? code[pc + 1] : code[pc + 2];
                        runtime_error(eval, eval->current_line, "Step limit exceeded (possible infinite loop)");
                    }
                    eval->had_error = 1;
                    goto fail;
                }
                pc += 3;
                VM_NEXT;
            VM_CASE(OP_LOAD_NAME): {
                NovaExpr* var = (NovaExpr*)c->ptrs[code[pc + 1]];
                const NovaValue* v = env_lookup_var_cached(eval, env, var);
                if (!v) {
                    vm_undefined(eval, var);
                    goto fail;
                }
                stack[sp++] = nova_clone_value(*v);
                pc += 2;
                VM_NEXT;
            }
            VM_CASE(OP_STORE_LOCAL):
                --sp;
                vm_store_slot(env, c, code[pc + 1], &stack[sp]);
                pc += 2;
                VM_NEXT;
            VM_CASE(OP_COMPOUND): {
                int slot = code[pc + 1];
                NovaTokenType op = (NovaTokenType)code[pc + 2];
                int line = code[pc + 3];
                NovaValue rhs = stack[--sp];
                pc += 4;
                if (env->name_lens[slot] >= 0) {
                    NovaValue* cur = &env->values[slot];
                    if (cur->kind == VAL_NUMBER && rhs.kind == VAL_NUMBER) {
                        if (op == TOK_PLUS_EQ) {
                            cur->as.number_val += rhs.as.number_val;
                        } else {
                            NovaValue combined;
                            if (eval_numeric_compound(eval, op, *cur, rhs, line, &combined)) {
                                cur->as.number_val = combined.as.number_val;
                            }
                        }
                        if (eval->had_error) goto fail;
                        VM_NEXT;
                    }
                    if (op == TOK_PLUS_EQ && cur->kind == VAL_STRING && rhs.kind == VAL_STRING) {
                        if (!string_append_in_place(cur, rhs.as.string_val.chars, rhs.as.string_val.length, 1)) {
                            runtime_error(eval, line, "Failed to concatenate strings in '+='");
                        }
                        nova_free_value(&rhs);
                        if (eval->had_error) goto fail;
                        VM_NEXT;
                    }
                }
                if (!vm_do_compound(eval, env, c, slot, op, line, rhs)) goto fail;
                VM_NEXT;
            }
            VM_CASE(OP_POP):
                nova_free_value(&stack[--sp]);
                pc++;
                VM_NEXT;
            VM_CASE(OP_UNARY):
                if (!vm_do_unary(eval, code + pc, stack, &sp)) goto fail;
                pc += 3;
                VM_NEXT;
            VM_CASE(OP_JUMP):
                pc = code[pc + 1];
                VM_NEXT;
            VM_CASE(OP_JUMP_IF_FALSE): {
                NovaValue v = stack[--sp];
                int t = is_truthy(v);
                nova_free_value(&v);
                pc = t ? pc + 2 : code[pc + 1];
                VM_NEXT;
            }
            VM_CASE(OP_AND):
                if (!is_truthy(stack[sp - 1])) {
                    pc = code[pc + 1];
                } else {
                    nova_free_value(&stack[--sp]);
                    pc += 2;
                }
                VM_NEXT;
            VM_CASE(OP_OR):
                if (is_truthy(stack[sp - 1])) {
                    pc = code[pc + 1];
                } else {
                    nova_free_value(&stack[--sp]);
                    pc += 2;
                }
                VM_NEXT;
            VM_CASE(OP_RETURN):
                result = exec_return(stack[--sp]);
                goto done;
            VM_CASE(OP_RETURN_NONE):
                result = exec_return(nova_val_none());
                goto done;
            VM_CASE(OP_LOAD_FN): {
                NovaExpr* var = (NovaExpr*)c->ptrs[code[pc + 1]];
                const NovaValue* v = env_lookup_var_cached(eval, env, var);
                if (!v) {
                    vm_undefined(eval, var);
                    goto fail;
                }
                if (v->kind == VAL_FUNC) {
                    stack[sp] = *v;
                    stack[sp++].kind = VM_KIND_BORROWED_FN;
                } else {
                    stack[sp++] = nova_clone_value(*v);
                }
                pc += 2;
                VM_NEXT;
            }
            VM_CASE(OP_CALL_FN): {
                int argc = code[pc + 1];
                NovaValue* base = &stack[sp - argc - 1];
                int done = 0;
                if (base[0].kind == VM_KIND_BORROWED_FN) {
                    done = vm_fast_call(eval, base, 2, base + 1, argc, code[pc + 2], base);
                    if (!done) { /* 일반 길로 가기 전에 진짜 값으로 */
                        base[0].kind = VAL_FUNC;
                        base[0] = nova_clone_value(base[0]);
                    }
                }
                if (!done) vm_do_call(eval, base, argc, code[pc + 2]);
                sp -= argc;
                pc += 3;
                if (eval->had_error) goto fail;
                VM_NEXT;
            }
            VM_CASE(OP_BUILTIN): {
                int argc = code[pc + 2];
                sp -= argc;
                vm_do_builtin(eval, env, code[pc + 1], (const NovaExpr*)c->ptrs[code[pc + 3]], &stack[sp], argc);
                sp++;
                pc += 4;
                if (eval->had_error) goto fail;
                VM_NEXT;
            }
            VM_CASE(OP_LEN_VAR): {
                int slot = code[pc + 1];
                const NovaExpr* call = (const NovaExpr*)c->ptrs[code[pc + 2]];
                const NovaValue* v = slot >= 0 && env->name_lens[slot] >= 0
                                         ? &env->values[slot] : env_lookup_var_cached(eval, env, call->as.call.args[0]);
                if (v && v->kind == VAL_LIST && v->as.list_val && v->as.list_val->ref_count > 0) {
                    stack[sp++] = nova_val_number((double)v->as.list_val->count);
                } else {
                    stack[sp++] = eval_call(eval, env, call); /* 문자열 · dict · 오류 */
                    if (eval->had_error) goto fail;
                }
                pc += 3;
                VM_NEXT;
            }
            VM_CASE(OP_PUSH_CHECK): {
                const NovaValue* v = vm_push_slot(eval, env, code[pc + 1], (const NovaExpr*)c->ptrs[code[pc + 2]]);
                if (!v) {
                    pc = code[pc + 3];
                    VM_NEXT;
                }
                stack[sp++] = nova_clone_value(*v);
                pc += 4;
                VM_NEXT;
            }
            VM_CASE(OP_PUSH): {
                sp -= 2;
                vm_do_push(eval, env, code[pc + 1], (const NovaExpr*)c->ptrs[code[pc + 2]], &stack[sp], code[pc + 3]);
                stack[sp++] = nova_val_none();
                pc += 4;
                if (eval->had_error) goto fail;
                VM_NEXT;
            }
            VM_CASE(OP_EVAL):
                stack[sp++] = eval_expr(eval, env, (const NovaExpr*)c->ptrs[code[pc + 1]]);
                pc += 2;
                if (eval->had_error) goto fail;
                VM_NEXT;
            VM_CASE(OP_EXEC): {
                NovaExecResult r = exec_stmt(eval, env, (const NovaStmt*)c->ptrs[code[pc + 1]]);
                if (eval->had_error) {
                    nova_free_value(&r.value);
                    goto fail;
                }
                if (r.flow == FLOW_NORMAL) {
                    nova_free_value(&r.value);
                    pc += 4;
                } else if (r.flow == FLOW_RETURN) {
                    result = r;
                    goto done;
                } else {
                    int target = r.flow == FLOW_BREAK ? code[pc + 2] : code[pc + 3];
                    if (target < 0) { /* 반복문 밖의 break · continue: 원래처럼 호출한 쪽이 오류를 낸다 */
                        result = r;
                        goto done;
                    }
                    nova_free_value(&r.value);
                    pc = target;
                }
                VM_NEXT;
            }
            VM_CASE(OP_CALL): {
                int argc = code[pc + 1];
                NovaValue* base = &stack[sp - argc - 1];
                if (!vm_fast_call(eval, base, 0, base + 1, argc, code[pc + 2], base)) {
                    vm_do_call(eval, base, argc, code[pc + 2]);
                }
                sp -= argc;
                pc += 3;
                if (eval->had_error) goto fail;
                VM_NEXT;
            }
            VM_CASE(OP_INDEX): {
                NovaValue idx = stack[--sp];
                NovaValue target = stack[sp - 1];
                NovaValue r;
                if (target.kind == VAL_LIST && idx.kind == VAL_NUMBER && target.as.list_val &&
                    target.as.list_val->ref_count > 0) {
                    long at = 0;
                    if (!resolve_index(target.as.list_val->count, idx.as.number_val, &at)) {
                        runtime_error(eval, code[pc + 1], "List index out of range");
                        r = nova_val_none();
                    } else {
                        r = nova_clone_value(target.as.list_val->items[at]);
                    }
                } else {
                    r = index_get_value(eval, &target, idx, code[pc + 1]);
                }
                nova_free_value(&idx);
                nova_free_value(&stack[sp - 1]);
                stack[sp - 1] = r;
                pc += 2;
                if (eval->had_error) goto fail;
                VM_NEXT;
            }
            VM_CASE(OP_LIST):
                if (!vm_do_list(eval, code + pc, stack, &sp)) goto fail;
                pc += 3;
                VM_NEXT;
            VM_CASE(OP_RANGE_PREP):
                if (!vm_do_range_prep(eval, code + pc, stack, &sp, temps)) goto fail;
                pc += 4;
                VM_NEXT;
            VM_CASE(OP_RANGE_NEXT): {
                double* t = &temps[code[pc + 1] * 3];
                double cur = t[0];
                if (!(t[2] > 0 ? cur < t[1] : cur > t[1])) {
                    pc = code[pc + 3];
                    VM_NEXT;
                }
                int slot = code[pc + 2];
                if (env->name_lens[slot] >= 0) {
                    NovaValue* dst = &env->values[slot];
                    if (dst->kind != VAL_NUMBER) {
                        NovaValue old = *dst;
                        *dst = nova_val_number(cur);
                        nova_free_value(&old);
                    } else {
                        dst->as.number_val = cur;
                    }
                } else {
                    stack[sp] = nova_val_number(cur);
                    vm_store_slot(env, c, slot, &stack[sp]);
                }
                t[0] = cur + t[2];
                pc += 4;
                VM_NEXT;
            }
            VM_CASE(OP_ITER_PREP):
                if (!vm_do_iter_prep(eval, code + pc, stack, &sp, iters)) goto fail;
                pc += 3;
                VM_NEXT;
            VM_CASE(OP_ITER_NEXT):
                if (!vm_iter_next(&iters[code[pc + 1]], &stack[sp])) {
                    pc = code[pc + 3];
                    VM_NEXT;
                }
                vm_store_slot(env, c, code[pc + 2], &stack[sp]);
                pc += 4;
                VM_NEXT;
            VM_CASE(OP_ITER_END): {
                VmIter* it = &iters[code[pc + 1]];
                nova_free_value(&it->value);
                pc += 2;
                VM_NEXT;
            }
            VM_DEFAULT:
                runtime_error(eval, eval->current_line, "Internal error: bad bytecode");
                goto fail;
        }
    }

fail:
    result = exec_normal(nova_val_none());
done:
    while (sp > 0) nova_free_value(&stack[--sp]);
    for (int i = 0; i < c->iters; i++) nova_free_value(&iters[i].value);
    free(heap_buf);
    return result;
}

static int vm_try_loop(NovaEvaluator* eval, NovaEnv* env, const NovaStmt* stmt, NovaExecResult* out) {
#ifdef NOVA_NO_VM
    (void)eval; (void)env; (void)stmt; (void)out;
    (void)vm_compile_loop;
    return 0;
#else
    if (stmt->kind == STMT_FOR && stmt->as.for_stmt.more_count != 0) return 0;
    void** slot = (void**)(stmt->kind == STMT_WHILE ? &((NovaStmt*)stmt)->as.while_stmt.vm_chunk
                                                     : &((NovaStmt*)stmt)->as.for_stmt.vm_chunk);
    void* cur = NOVA_PTR_LOAD(slot);
    if (cur == NOVA_VM_FAILED) return 0;
    if (!cur) {
        NovaChunk* made = vm_compile_loop(stmt);
        void* want = made ? (void*)made : NOVA_VM_FAILED;
        if (NOVA_PTR_CAS(slot, NULL, want)) {
            cur = want;
        } else {
            nova_vm_chunk_free(made);
            cur = NOVA_PTR_LOAD(slot);
        }
        if (cur == NOVA_VM_FAILED || !cur) return 0;
    }
    *out = vm_run(eval, env, (const NovaChunk*)cur);
    return 1;
#endif
}

NovaValue nova_call_value_quick(NovaEvaluator* eval, NovaValue callee, int argc, const NovaValue* argv) {
    if (!eval || eval->had_error) return nova_val_none();
    if (callee.kind == VAL_FUNC && argc >= 0 && argc <= 8 && (argc == 0 || argv)) {
        NovaValue args[8];
        NovaValue fn = nova_clone_value(callee); /* 부른 쪽의 값은 그대로 두려고 */
        NovaValue r;
        for (int i = 0; i < argc; i++) args[i] = nova_clone_value(argv[i]);
        if (vm_fast_call(eval, &fn, 0, args, argc, 0, &r)) return r;
        for (int i = 0; i < argc; i++) nova_free_value(&args[i]);
        nova_free_value(&fn);
    }
    return nova_call_value(eval, callee, argc, argv, 0);
}

/* call_value_kw_impl 이 함수 몸체를 실행할 때 부른다. 매개변수는 이미 env 에 들어 있다 */
static NovaExecResult vm_exec_function_body(NovaEvaluator* eval, NovaEnv* env, const NovaStmt* decl) {
    NovaChunk* c = vm_chunk_for(decl);
    if (c && env->count == c->base &&
        nova_env_push_hidden(env, decl, c->slot_names + c->base, c->slot_lens + c->base, c->slot_count - c->base)) {
        return vm_run(eval, env, c);
    }
    return exec_stmt(eval, env, decl->as.func_def.body);
}

#endif
