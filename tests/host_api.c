#include "nova_host.h"

#include <stdio.h>
#include <string.h>

static NovaValue native_raise_network_error(NovaEvaluator* eval, int argc,
                                            const NovaValue* argv, void* user_data) {
    (void)argc;
    (void)argv;
    (void)user_data;
    nova_raise_typed(eval, "NetworkError", 73, "connection reset");
    return nova_val_none();
}

static NovaEvaluator* evaluator_to_destroy;

static NovaValue native_destroy_evaluator(NovaEvaluator* eval, int argc,
                                          const NovaValue* argv, void* user_data) {
    (void)eval;
    (void)argc;
    (void)argv;
    (void)user_data;
    if (evaluator_to_destroy) {
        nova_evaluator_free(evaluator_to_destroy);
        evaluator_to_destroy = NULL;
    }
    return nova_val_none();
}

static int global_string_equals(const NovaEvaluator* eval, const char* name,
                                const char* expected) {
    const char* value = NULL;
    int length = 0;
    size_t expected_length = strlen(expected);
    return nova_host_get_string(eval, name, &value, &length) &&
           value &&
           (size_t)length == expected_length &&
           memcmp(value, expected, expected_length) == 0;
}

int main(void) {
    NovaEvaluator eval;
    nova_evaluator_init(&eval);
    int ok = 0;

    if (!nova_host_register_fn(&eval, "raise_network_error", native_raise_network_error)) {
        fprintf(stderr, "failed to register native error function\n");
        goto cleanup;
    }

    const char* source =
        "try:\n"
        "    raise_network_error()\n"
        "catch message:\n"
        "    captured_message = message\n"
        "    captured_type = error_type()\n"
        "    captured_code = error_code()\n";
    if (!nova_host_eval_string(&eval, source)) {
        fprintf(stderr, "typed host error was not caught by NOVA\n");
        goto cleanup;
    }

    double captured_code = 0;
    if (!global_string_equals(&eval, "captured_message", "connection reset") ||
        !global_string_equals(&eval, "captured_type", "NetworkError") ||
        !nova_host_get_number(&eval, "captured_code", &captured_code) ||
        captured_code != 73) {
        fprintf(stderr, "NOVA did not expose the typed error to catch\n");
        goto cleanup;
    }

    if (!eval.last_error_msg || strcmp(eval.last_error_msg, "connection reset") != 0 ||
        !eval.last_error_type || strcmp(eval.last_error_type, "NetworkError") != 0 ||
        eval.last_error_code != 73) {
        fprintf(stderr, "host error metadata did not preserve the custom type and code\n");
        goto cleanup;
    }

    if (!nova_host_eval_string(&eval, "host_call_completed = True") ||
        eval.had_error || eval.caught_error) {
        fprintf(stderr, "a caught typed error blocked the next host evaluation\n");
        goto cleanup;
    }
    if (!eval.last_error_msg || strcmp(eval.last_error_msg, "connection reset") != 0 ||
        !eval.last_error_type || strcmp(eval.last_error_type, "NetworkError") != 0 ||
        eval.last_error_code != 73) {
        fprintf(stderr, "the last typed error metadata did not survive the next host call\n");
        goto cleanup;
    }

    if (nova_host_eval_string(&eval,
            "make explode():\n"
            "    throw 'failure'\n"
            "explode()")) {
        fprintf(stderr, "uncaught runtime error was not reported\n");
        goto cleanup;
    }
    if (!nova_host_eval_string(&eval, "after_error = True") || eval.had_error ||
        eval.call_depth != 0) {
        fprintf(stderr, "evaluator did not recover after an uncaught runtime error\n");
        goto cleanup;
    }

    NovaEvaluator peer;
    nova_evaluator_init(&peer);
    if (!nova_host_eval_string(&peer, "peer_ready = True") ||
        !nova_host_register_fn(&eval, "destroy_peer", native_destroy_evaluator)) {
        fprintf(stderr, "failed to initialize evaluator independence check\n");
        nova_evaluator_free(&peer);
        goto cleanup;
    }
    evaluator_to_destroy = &peer;
    if (!nova_host_eval_string(&eval,
            "counter = 0\n"
            "make bump():\n"
            "    global counter\n"
            "    destroy_peer()\n"
            "    counter += 1\n"
            "bump()")) {
        fprintf(stderr, "active evaluator failed while another evaluator was destroyed\n");
        if (evaluator_to_destroy) nova_evaluator_free(evaluator_to_destroy);
        evaluator_to_destroy = NULL;
        goto cleanup;
    }
    if (evaluator_to_destroy) {
        fprintf(stderr, "native evaluator cleanup callback was not invoked\n");
        nova_evaluator_free(evaluator_to_destroy);
        evaluator_to_destroy = NULL;
        goto cleanup;
    }
    double counter = 0;
    if (!nova_host_get_number(&eval, "counter", &counter) || counter != 1) {
        fprintf(stderr, "destroying a peer evaluator changed active global scope behavior\n");
        goto cleanup;
    }

    /* 손잡이로 부르기 (nova_host_get_func / call_cached / call_numbers) */
    {
        NovaEvaluator h;
        nova_evaluator_init(&h);
        NovaHostFunc* f = NULL;
        NovaHostFunc* g = NULL;
        int hok = 0;
        if (!nova_host_eval_string(&h, "make speed(a, b):\n    return a * 10 + b\nmake label(x):\n    return f'#{x}'\nmake spin():\n    while True:\n        pass\n")) {
            fprintf(stderr, "cached: setup failed\n");
            goto hdone;
        }
        if (nova_host_get_func(&h, "no_such_fn") != NULL) {
            fprintf(stderr, "cached: missing function returned a handle\n");
            goto hdone;
        }
        f = nova_host_get_func(&h, "speed");
        g = nova_host_get_func(&h, "label");
        if (!f || !g) {
            fprintf(stderr, "cached: handle lookup failed\n");
            goto hdone;
        }
        double nums[2] = {3, 4}, out = 0;
        for (int i = 0; i < 1000; i++) {
            if (!nova_host_call_numbers(&h, f, 2, nums, &out) || out != 34) {
                fprintf(stderr, "cached: numbers call wrong (%g)\n", out);
                goto hdone;
            }
        }
        NovaValue arg = nova_val_number(7), res;
        if (!nova_host_call_cached(&h, g, 1, &arg, &res) || res.kind != VAL_STRING ||
            strcmp(res.as.string_val.chars, "#7") != 0) {
            fprintf(stderr, "cached: string result wrong\n");
            goto hdone;
        }
        nova_free_value(&res);
        /* 함수를 다시 정의하면 손잡이도 새 함수를 부른다 */
        if (!nova_host_eval_string(&h, "make speed(a, b):\n    return a - b\n") ||
            !nova_host_call_numbers(&h, f, 2, nums, &out) || out != -1) {
            fprintf(stderr, "cached: redefined function not followed (%g)\n", out);
            goto hdone;
        }
        /* 인자 수가 틀리면 오류 (0), 다음 호출은 다시 된다 */
        if (nova_host_call_numbers(&h, f, 1, nums, &out)) {
            fprintf(stderr, "cached: wrong arity accepted\n");
            goto hdone;
        }
        if (!nova_host_call_numbers(&h, f, 2, nums, &out) || out != -1) {
            fprintf(stderr, "cached: call after error failed\n");
            goto hdone;
        }
        /* 단계 한도는 손잡이 호출에도 걸린다 */
        NovaHostFunc* sp = nova_host_get_func(&h, "spin");
        nova_host_set_step_limit(&h, 10000);
        int spun = sp ? nova_host_call_cached(&h, sp, 0, NULL, NULL) : 1;
        nova_host_func_free(sp);
        if (spun || !h.aborted) {
            fprintf(stderr, "cached: step limit not applied\n");
            goto hdone;
        }
        hok = 1;
    hdone:
        nova_host_func_free(f);
        nova_host_func_free(g);
        nova_evaluator_free(&h);
        if (!hok) goto cleanup;
    }

    /* 순환 수거: 서로 가리키는 객체를 풀고, 호스트가 든 값은 evaluator 가 없어진 뒤에도 안전하다 */
    {
        NovaEvaluator g;
        nova_evaluator_init(&g);
        nova_host_set_gc_threshold(&g, 0);
        NovaValue kept;
        memset(&kept, 0, sizeof kept);
        int gok = nova_host_eval_string(&g, "class A: pass\nmake pair():\n    a = A()\n    b = A()\n    a.o = b\n    b.o = a\n    return a\nfor i in range(50): pair()\n") &&
                  nova_host_call_func(&g, "pair", 0, NULL, &kept) && kept.kind == VAL_INSTANCE;
        int freed = nova_host_collect_garbage(&g);
        int again = nova_host_collect_garbage(&g);
        if (freed != 100 || again != 0) {
            fprintf(stderr, "gc: freed %d then %d (want 100, 0)\n", freed, again);
            gok = 0;
        }
        if (gok && kept.as.instance_val->prop_count != 1) gok = 0;
        nova_evaluator_free(&g);
        if (gok && kept.as.instance_val->prop_count == 1) {
            nova_free_value(&kept.as.instance_val->prop_values[0]); /* 호스트가 순환을 직접 끊는다 */
        }
        nova_free_value(&kept);
        if (!gok) {
            fprintf(stderr, "gc: cycle collection test failed\n");
            goto cleanup;
        }
    }

    ok = 1;

cleanup:
    nova_evaluator_free(&eval);
    if (ok) {
        puts("C host typed error test passed");
    }
    return ok ? 0 : 1;
}
