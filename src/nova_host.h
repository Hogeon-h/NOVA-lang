#ifndef NOVA_HOST_H
#define NOVA_HOST_H

#include "eval.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 스레드 규칙: 파싱한 프로그램(NovaProgram) 하나는 여러 스레드의 평가기가 동시에 실행해도 된다.
   평가기(NovaEvaluator)와 그 값(NovaValue), userdata 는 한 번에 한 스레드만 쓴다 */

/* 엔진 컨텍스트(World, Scene, EntityManager 등) 연결 */
void nova_host_set_userdata(NovaEvaluator* eval, void* user_data);
void* nova_host_get_userdata(const NovaEvaluator* eval);

/* C 함수를 NOVA 전역 함수로 등록 */
int nova_host_register_fn(NovaEvaluator* eval, const char* name, NovaNativeFn fn);

/* 문자열 또는 .nova 파일 실행 */
int nova_host_eval_string(NovaEvaluator* eval, const char* source);
int nova_host_eval_file(NovaEvaluator* eval, const char* path);

/* 전역 변수 읽기 / 쓰기 */
int nova_host_set_number(NovaEvaluator* eval, const char* name, double value);
int nova_host_get_number(const NovaEvaluator* eval, const char* name, double* out_value);
int nova_host_set_string(NovaEvaluator* eval, const char* name, const char* value);
int nova_host_get_string(const NovaEvaluator* eval, const char* name, const char** out_chars, int* out_len);

/* NOVA로 정의된 make 함수/호출 가능 객체 호출 (예: on_update, on_collision) */
int nova_host_call_func(NovaEvaluator* eval, const char* func_name,
                        int argc, const NovaValue* argv, NovaValue* out_result);

/* 스크립트 재귀에 쓸 C 스택 한도 (바이트, 기본 512KB). 넘으면 NOVA 오류로 멈춘다.
   모든 evaluator 에 같이 적용되므로 프로그램 시작 때 한 번, 가장 작은 스레드 스택의 절반쯤으로 */
void nova_host_set_max_stack(size_t bytes);

/* 매 프레임 부르는 함수용 (on_update 등): 이름 찾기를 한 번만 하고 손잡이(handle)로 부른다.
   손잡이는 이름을 기억한다: 스크립트를 다시 읽어 함수가 바뀌어도 새 함수를 부른다.
   evaluator 하나에 묶인다. 다 쓰면 nova_host_func_free (evaluator 보다 먼저 · 나중 상관없음) */
typedef struct NovaHostFunc NovaHostFunc;
NovaHostFunc* nova_host_get_func(NovaEvaluator* eval, const char* func_name); /* 없으면 NULL */
int nova_host_call_cached(NovaEvaluator* eval, NovaHostFunc* fn,
                          int argc, const NovaValue* argv, NovaValue* out_result);
/* 숫자 인자 · 숫자 결과만 쓰는 호출 (값 만들기 · 바꾸기를 호스트가 안 해도 됨). 결과가 숫자가 아니면 *out 은 그대로 */
int nova_host_call_numbers(NovaEvaluator* eval, NovaHostFunc* fn,
                           int argc, const double* args, double* out_number);
void nova_host_func_free(NovaHostFunc* fn);

#ifdef __cplusplus
}
#endif

/* 호스트 호출 한 번에 실행할 수 있는 문장 수 (0 = 무제한). 무한 루프 방지 */
void nova_host_set_step_limit(NovaEvaluator* eval, long long max_steps);

/* 아무도 못 닿는데 서로 가리켜서 남은 객체 · 클로저를 지금 푼다. 푼 수를 돌려준다.
   자동으로도 되지만, 게임이 바쁘지 않은 때 (로딩 · 랩 사이) 에 부르면 프레임 중간에 안 걸린다 */
int nova_host_collect_garbage(NovaEvaluator* eval);
/* 살아 있는 객체가 이 수를 넘으면 자동으로 푼다 (기본 10000, 그 뒤로는 남은 수의 2 배마다). 0 = 자동은 끔 */
void nova_host_set_gc_threshold(NovaEvaluator* eval, int objects);

/* random() 시드. 같은 시드 → 같은 난수 (리플레이 · 멀티플레이). 기본은 고정값 */
void nova_host_set_seed(NovaEvaluator* eval, unsigned long long seed);

/* import "파일.nova" 를 찾을 폴더. NULL 이면 import 를 끈다 (기본). 이 폴더 밖 (절대 경로 · ..) 은 못 읽는다 */
void nova_host_set_import_dir(NovaEvaluator* eval, const char* dir);

#endif