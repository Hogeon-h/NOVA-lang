#ifndef NOVA_EVAL_H
#define NOVA_EVAL_H

#include "parser.h"
#include <stddef.h>

typedef enum {
    VAL_NONE = 0,
    VAL_BOOL,
    VAL_NUMBER,
    VAL_STRING,
    VAL_LIST,
    VAL_FUNC,
    VAL_NATIVE_FUNC,
    VAL_CLASS,
    VAL_INSTANCE,
    VAL_BOUND_METHOD,
    VAL_DICT /* 맨 뒤에 추가: 앞의 번호는 호스트(GRIDLINE 등)가 쓰니 바꾸지 않는다 */
} NovaValueKind;

typedef struct NovaEnv NovaEnv;
typedef struct NovaEvaluator NovaEvaluator;
typedef struct NovaValue NovaValue;
typedef struct NovaList NovaList;
typedef struct NovaClass NovaClass;
typedef struct NovaInstance NovaInstance;
typedef struct NovaBoundMethod NovaBoundMethod;
typedef struct NovaDict NovaDict;

typedef NovaValue (*NovaNativeFn)(NovaEvaluator* eval, int argc, const NovaValue* argv, void* user_data);

/* 순환 참조 수거 (mem.c): 객체 · 클래스 · env 는 evaluator 의 목록에 걸려 있다 */
typedef struct NovaHeap NovaHeap;
typedef struct NovaGcLink {
    struct NovaGcLink* prev; /* 목록에 없으면 NULL */
    struct NovaGcLink* next;
    int refs;                /* 수거하는 동안만 씀 */
} NovaGcLink;

struct NovaList {
    NovaValue* items;
    int count;
    int capacity;
    int ref_count;
    int gc_refs;     /* 수거하는 동안만 씀 (평소 0) */
};

/* dict: 넣은 순서를 지키는 해시 테이블. 키는 문자열 · 숫자 · True/False · None */
struct NovaDict {
    NovaValue* keys;
    NovaValue* values;
    int count;
    int capacity;
    int* index;      /* 해시 칸 → 항목 번호 (-1 = 빈 칸), 크기 index_cap (2 의 거듭제곱) */
    int index_cap;
    int ref_count;
    int gc_refs;
};

struct NovaClass {
    char* name;
    NovaEnv* closure;
    const NovaStmt* decl; /* STMT_CLASS_DEF */
    int ref_count;
    NovaClass* base;      /* class B(A): 의 A (없으면 NULL) */
    NovaDict* vars;       /* 클래스 변수 (이름 → 값). 없으면 NULL */
    NovaGcLink gc;
    /* 객체들이 같이 쓰는 속성 이름 (i 번째로 생긴 속성의 이름). 한번 넣으면 안 바뀌고 클래스가 놓는다 */
    char** shape;
    int shape_count;
    int prop_guess;       /* 지난 객체가 init 뒤에 가진 속성 수: 다음 객체의 자리를 미리 잡는다 */
};

struct NovaInstance {
    NovaClass* klass;
    char** prop_names;
    NovaValue* prop_values;
    int prop_count;
    int prop_capacity;
    int ref_count;
    NovaGcLink gc;
    int props_inline;     /* 속성 배열이 이 객체와 한 덩어리인지 (따로 free 하면 안 됨) */
    int in_shape;         /* 지금까지의 속성 이름이 전부 klass->shape 의 앞부분과 같은지 */
};

struct NovaValue {
    NovaValueKind kind;
    union {
        int bool_val;
        double number_val;
        struct {
            char* chars;
            int length;
        } string_val;
        NovaList* list_val;
        struct {
            const NovaStmt* decl; /* STMT_FUNC_DEF or EXPR_LAMBDA */
            NovaEnv* closure;
        } func_val;
        NovaNativeFn native_fn;
        NovaClass* class_val;
        NovaInstance* instance_val;
        NovaBoundMethod* bound_method_val;
        NovaDict* dict_val;
    } as;
};

struct NovaBoundMethod {
    NovaValue receiver; /* VAL_INSTANCE */
    NovaValue method;   /* VAL_FUNC */
    int ref_count;
    int gc_refs;
};

struct NovaEnv {
    NovaEnv* parent;
    int ref_count;
    int is_evaluator_root;
    char** names;
    int* name_lens;
    int* name_index;
    int name_index_capacity;
    NovaValue* values;
    int count;
    int capacity;
    char** consts;   /* const 로 만든 이름 (다시 넣으면 오류) */
    int const_count;
    char** global_names;
    int* global_name_lens;
    int global_count;
    int global_capacity;
    /* 앞에서부터 borrowed_names 개의 이름은 names_owner(함수 선언 AST)의 매개변수 이름을 빌려 쓴다 (복사 · 해제 안 함).
       names_owner 는 이 env 가 붙잡고 있어서 이름이 먼저 사라지지 않는다 */
    int borrowed_names;
    const NovaStmt* names_owner;
    char** nonlocal_names; /* nonlocal 로 선언한 이름: 대입하면 바깥 함수의 변수를 바꾼다 */
    int* nonlocal_name_lens;
    int nonlocal_count;
    NovaHeap* heap; /* 이 env 를 만든 evaluator 의 목록 (부모에게서 물려받음) */
    NovaGcLink gc;
};

struct NovaEvaluator {
    NovaEnv* globals;
    void* user_data;
    int had_error;
    int caught_error;
    char* last_error_msg;
    char* last_error_type;
    int last_error_code;
    int try_depth;  /* 지금 try 블록 안인지 (오류를 stderr 에 찍을지) */
    int call_depth; /* 함수 호출 깊이 (너무 깊은 재귀를 막는다) */
    const char* stack_base; /* 가장 바깥 호출 때의 C 스택 위치 (실제 스택 사용량 계산용) */
    long long max_steps;    /* 호스트 호출 한 번에 실행할 수 있는 문장 수 (0 = 무제한). 무한 루프 방지 */
    long long steps;        /* 이번 호스트 호출에서 실행한 문장 수 */
    int aborted;            /* 단계 한도를 넘어 멈춤: try 로 잡을 수 없다 */
    int current_line;       /* 지금 실행 중인 줄 (네이티브 함수 오류 메시지용) */
    unsigned long long rng_state; /* random() 상태. 같은 시드 → 같은 결과 (리플레이 · 멀티플레이) */
    const char* import_dir; /* import 기준 폴더 (NULL 이면 import 끔) */
    void* modules;          /* 불러온 import 파일 (중복 방지 · 해제용) */
    void* env_cache;        /* 끝난 함수 호출의 env 를 다시 쓰려고 모아 둔다 (eval.c 내부용, nova_evaluator_free 가 해제) */
};

/* Evaluator lifecycle & execution */
void nova_evaluator_init(NovaEvaluator* eval);
void nova_evaluator_free(NovaEvaluator* eval);
NovaValue nova_eval_program(NovaEvaluator* eval, const NovaProgram* program);
NovaValue nova_call_value(NovaEvaluator* eval, NovaValue callee, int argc, const NovaValue* argv, int line);
/* nova_call_value 와 같지만 바이트코드 함수면 짧은 길로 (호스트가 매 프레임 부를 때) */
/* 리스트 · 문자열 (글자) · dict (키) 를 리스트로 (새 참조). 다른 종류는 NULL */
NovaList* nova_value_as_list(NovaValue v);
/* 재귀에 쓸 C 스택 한도 (기본 512KB). 호스트 스레드 스택보다 넉넉히 작게 */
void nova_set_max_stack_bytes(size_t bytes);
NovaValue nova_call_value_quick(NovaEvaluator* eval, NovaValue callee, int argc, const NovaValue* argv);
/* 네이티브 함수에서 NOVA 오류를 낸다 (try 로 잡을 수 있음) */
void nova_raise(NovaEvaluator* eval, const char* msg);
/* Raise a catchable error with host-defined classification metadata. */
void nova_raise_typed(NovaEvaluator* eval, const char* type, int code, const char* msg);
/* 표준 라이브러리 (stdlib.c): nova_evaluator_init 이 부른다 */
void nova_stdlib_register(NovaEvaluator* eval);
NovaValue nova_call_value_kw(NovaEvaluator* eval, NovaValue callee,
                             int argc, const NovaValue* argv,
                             const char* const* arg_names,
                             const int* arg_name_lens,
                             int line);

/* Value constructors & lifetime */
NovaValue nova_val_none(void);
NovaValue nova_val_bool(int b);
NovaValue nova_val_number(double n);
NovaValue nova_val_string_n(const char* s, int len);
NovaValue nova_val_list_take(NovaList* list);
NovaValue nova_val_func(const NovaStmt* decl, NovaEnv* closure);
NovaValue nova_clone_value(NovaValue val);
void nova_free_value(NovaValue* val);
void nova_print_value(NovaValue val);

/* List helpers (CoW supported) */
NovaList* nova_list_new(int capacity);
void nova_list_release(NovaList* list);
int nova_list_append(NovaList* list, NovaValue val);
int nova_list_insert_at(NovaList* list, int index, NovaValue val);
void nova_list_clear_items(NovaList* list);
int nova_list_detach_for_mutation(NovaList** list_ptr);

/* Environment & string allocation helpers */
NovaEnv* nova_env_new(NovaEnv* parent);
void nova_env_release(NovaEnv* env);
void nova_env_clear_entries(NovaEnv* env);
char* nova_dup_n(const char* src, int len);

#endif