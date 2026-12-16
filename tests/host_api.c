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

    ok = 1;

cleanup:
    nova_evaluator_free(&eval);
    if (ok) {
        puts("C host typed error test passed");
    }
    return ok ? 0 : 1;
}
