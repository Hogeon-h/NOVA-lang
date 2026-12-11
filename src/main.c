#include "nova_host.h"
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>

#define NOVA_MAX_SOURCE_BYTES ((size_t)(64U * 1024U * 1024U))

typedef struct {
    int spawned_count;
    double elapsed_time;
} GameContext;

/* NOVA 스크립트에서 호출할 C 함수: spawn_enemy(hp) */
static NovaValue native_spawn_enemy(NovaEvaluator* eval, int argc, const NovaValue* argv, void* user_data) {
    (void)eval;
    GameContext* ctx = (GameContext*)user_data;

    double hp = 100.0;
    if (argc >= 1 && argv && argv[0].kind == VAL_NUMBER) {
        hp = argv[0].as.number_val;
    }

    if (ctx) {
        ctx->spawned_count++;
        printf("[Host C] Spawned enemy #%d (hp=%.0f, t=%.2fs)\n",
               ctx->spawned_count, hp, ctx->elapsed_time);
    }

    NovaValue ret;
    ret.kind = VAL_NUMBER;
    ret.as.number_val = ctx ? (double)ctx->spawned_count : 1.0;
    return ret;
}

static char* read_file_all(const char* path) {
    if (!path || path[0] == '\0') {
        fprintf(stderr, "Error: Invalid file path\n");
        return NULL;
    }

    struct stat st;
    if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
        fprintf(stderr, "Error: '%s' is a directory\n", path);
        return NULL;
    }

    FILE* fp = fopen(path, "rb");
    if (!fp) {
        fprintf(stderr, "Error: Could not open file '%s'\n", path);
        return NULL;
    }

    if (fseek(fp, 0, SEEK_END) != 0) {
        fprintf(stderr, "Error: Could not seek file '%s'\n", path);
        fclose(fp);
        return NULL;
    }

    long raw_size = ftell(fp);
    if (raw_size < 0) {
        fprintf(stderr, "Error: Could not determine size of '%s'\n", path);
        fclose(fp);
        return NULL;
    }

    size_t size = (size_t)raw_size;
    if (size > NOVA_MAX_SOURCE_BYTES || size >= SIZE_MAX) {
        fprintf(stderr, "Error: File '%s' exceeds maximum allowed size\n", path);
        fclose(fp);
        return NULL;
    }

    rewind(fp);

    char* buffer = (char*)malloc(size + 1);
    if (!buffer) {
        fprintf(stderr, "Error: Out of memory while reading '%s'\n", path);
        fclose(fp);
        return NULL;
    }

    if (size > 0) {
        size_t read_bytes = fread(buffer, 1, size, fp);
        if (read_bytes != size) {
            fprintf(stderr, "Error: Failed to read full contents of '%s'\n", path);
            free(buffer);
            fclose(fp);
            return NULL;
        }
    }

    fclose(fp);
    buffer[size] = '\0';
    return buffer;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <script.nova>\n", argv[0]);
        return 1;
    }

    char* source = read_file_all(argv[1]);
    if (!source) {
        return 1;
    }

    GameContext game_ctx = {0, 0.0};

    NovaEvaluator eval;
    nova_evaluator_init(&eval);
    nova_host_set_userdata(&eval, &game_ctx);
    nova_host_register_fn(&eval, "spawn_enemy", native_spawn_enemy);
    nova_host_set_number(&eval, "dt", 0.016);

    int exit_code = 0;

    if (!nova_host_eval_string(&eval, source) || eval.had_error) {
        exit_code = 1;
    } else {
        /* 스크립트에 make on_update(delta): 가 정의되어 있다면 3프레임 시뮬레이션 호출 */
        for (int frame = 1; frame <= 3; frame++) {
            double dt = 0.016 * (double)frame;
            game_ctx.elapsed_time = dt;
            nova_host_set_number(&eval, "dt", dt);

            NovaValue arg_dt;
            arg_dt.kind = VAL_NUMBER;
            arg_dt.as.number_val = dt;

            NovaValue hook_result;
            hook_result.kind = VAL_NONE;

            if (nova_host_call_func(&eval, "on_update", 1, &arg_dt, &hook_result)) {
                nova_free_value(&hook_result);
            }
            if (eval.had_error) {
                exit_code = 1;
                break;
            }
        }
    }

    nova_evaluator_free(&eval);
    free(source);
    return exit_code;
}