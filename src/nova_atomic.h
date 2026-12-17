#ifndef NOVA_ATOMIC_H
#define NOVA_ATOMIC_H

/* 엔진 내부용 (공개 API 아님).
   파싱한 프로그램(AST) 하나를 여러 스레드의 평가기가 동시에 실행해도 안전하게 하려고 쓴다.
   - AST 노드의 ref_count (함수 · 람다 · 클래스 값이 붙잡음): 원자적으로 늘리고 줄인다
   - AST 노드에 적어 두는 실행 힌트 (변수 칸 기억 등): 원자적으로 읽고 쓴다 (순서 보장 없음).
     힌트는 쓰기 전에 항상 이름을 다시 확인하므로 다른 스레드가 덮어써도 결과는 같고 조금 느려질 뿐이다.
   GCC · Clang 에서는 일반 읽기 · 쓰기와 같은 명령이 나와서 힌트 비용은 0 이다 */

#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
/* MSVC 의 long 은 32 비트라 int 칸에 그대로 쓸 수 있다. 정렬된 int 읽기 · 쓰기는 x86 · x64 · ARM64 에서 원자적 */
#define NOVA_RC_INC(p) ((int)_InterlockedIncrement((volatile long*)(p)))
#define NOVA_RC_DEC(p) ((int)_InterlockedDecrement((volatile long*)(p)))
#define NOVA_HINT_LOAD(p) (*(const volatile int*)(p))
#define NOVA_HINT_STORE(p, v) (*(volatile int*)(p) = (v))
#elif defined(__GNUC__) || defined(__clang__)
#define NOVA_RC_INC(p) __atomic_add_fetch((p), 1, __ATOMIC_RELAXED)
#define NOVA_RC_DEC(p) __atomic_sub_fetch((p), 1, __ATOMIC_ACQ_REL)
#define NOVA_HINT_LOAD(p) __atomic_load_n((p), __ATOMIC_RELAXED)
#define NOVA_HINT_STORE(p, v) __atomic_store_n((p), (v), __ATOMIC_RELAXED)
#else
/* 알 수 없는 컴파일러: 한 스레드에서만 쓴다고 보고 일반 연산 */
#define NOVA_RC_INC(p) (++*(p))
#define NOVA_RC_DEC(p) (--*(p))
#define NOVA_HINT_LOAD(p) (*(p))
#define NOVA_HINT_STORE(p, v) (*(p) = (v))
#endif

#endif
