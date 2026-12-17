/* 파싱한 프로그램 하나를 여러 스레드의 평가기가 동시에 실행하는 테스트 (make thread-test, ThreadSanitizer).
   평가기(NovaEvaluator)와 값은 스레드마다 따로 쓰고, 공유하는 것은 파싱 결과(NovaProgram)뿐이다.
   스레드마다 계산한 결과가 한 스레드에서 실행한 결과와 같은지도 확인한다 */
#include "nova_host.h"
#include "lexer.h"
#include "parser.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char* SRC =
"class Body:\n"
"    make init(self, x):\n"
"        self.x = x\n"
"    make step(self, dt):\n"
"        self.x = self.x + dt\n"
"        return self.x\n"
"class Car(Body):\n"
"    make step(self, dt):\n"
"        return super().step(dt * 2)\n"
"make add(a, b):\n"
"    return a + b\n"
"sq = lambda v: v * v\n"
"cars = []\n"
"for i in range(20):\n"
"    push(cars, Car(i) if i % 2 == 0 else Body(i))\n"
"total = 0\n"
"make on_update(dt):\n"
"    global total\n"
"    for c in cars:\n"
"        total = add(total, sq(c.step(dt)))\n"
"    names = [f\"{k}:{v}\" for k, v in items({\"a\": 1, \"b\": 2})]\n"
"    f = add\n"
"    g = lambda q: f(q, len(names))\n"
"    return g(total)\n";

#define THREADS 4
#define ROUNDS 10
#define CALLS 40

static NovaProgram prog;
static double expected_total;

static double run_once(void) {
    NovaEvaluator ev;
    nova_evaluator_init(&ev);
    NovaValue r = nova_eval_program(&ev, &prog);
    nova_free_value(&r);
    NovaValue a;
    memset(&a, 0, sizeof a);
    a.kind = VAL_NUMBER;
    a.as.number_val = 0.5;
    for (int i = 0; i < CALLS; i++) {
        NovaValue out;
        if (!nova_host_call_func(&ev, "on_update", 1, &a, &out)) {
            fprintf(stderr, "call failed\n");
            exit(1);
        }
        nova_free_value(&out);
    }
    double t = -1;
    if (!nova_host_get_number(&ev, "total", &t)) {
        fprintf(stderr, "total missing\n");
        exit(1);
    }
    nova_evaluator_free(&ev);
    return t;
}

static void* worker(void* arg) {
    (void)arg;
    for (int round = 0; round < ROUNDS; round++) {
        double t = run_once();
        if (t != expected_total) {
            fprintf(stderr, "wrong total %f (want %f)\n", t, expected_total);
            exit(1);
        }
    }
    return NULL;
}

int main(void) {
    NovaLexer lx;
    nova_lexer_init(&lx, SRC);
    NovaParser ps;
    nova_parser_init(&ps, &lx);
    prog = nova_parse_program(&ps);
    if (ps.had_error) {
        fprintf(stderr, "parse error\n");
        return 1;
    }
    expected_total = run_once();
    pthread_t th[THREADS];
    for (int i = 0; i < THREADS; i++) pthread_create(&th[i], NULL, worker, NULL);
    for (int i = 0; i < THREADS; i++) pthread_join(th[i], NULL);
    nova_free_program(&prog);
    puts("shared program ok");
    return 0;
}
