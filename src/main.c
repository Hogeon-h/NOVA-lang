#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif
#include "nova_host.h"
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <process.h>
#else
#include <sys/resource.h>
#endif

/* MSVC 에는 S_ISDIR 가 없다 */
#if !defined(S_ISDIR) && defined(_S_IFMT) && defined(_S_IFDIR)
#define S_ISDIR(m) (((m) & _S_IFMT) == _S_IFDIR)
#endif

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

static int run_cli(int argc, char** argv) {
    /* nova [--max-steps N] <script.nova> */
    long long max_steps = 0;
    int ai = 1;
    if (argc >= 3 && strcmp(argv[1], "--max-steps") == 0) {
        max_steps = strtoll(argv[2], NULL, 10);
        ai = 3;
    }
    if (argc <= ai) {
        fprintf(stderr, "Usage: %s [--max-steps N] <script.nova>\n", argv[0]);
        return 1;
    }

    char* source = read_file_all(argv[ai]);
    if (!source) {
        return 1;
    }

    GameContext game_ctx = {0, 0.0};

    NovaEvaluator eval;
    nova_evaluator_init(&eval);
    nova_host_set_userdata(&eval, &game_ctx);
    nova_host_register_fn(&eval, "spawn_enemy", native_spawn_enemy);
    nova_host_set_number(&eval, "dt", 0.016);
    nova_host_set_step_limit(&eval, max_steps);
    /* import 는 스크립트가 있는 폴더 기준 */
    {
        const char* sp = argv[ai];
        const char* slash = strrchr(sp, '/');
        const char* bslash = strrchr(sp, '\\');
        if (bslash && (!slash || bslash > slash)) slash = bslash;
        if (slash) {
            char dir[1024];
            size_t n = (size_t)(slash - sp);
            if (n >= sizeof dir) n = sizeof dir - 1;
            memcpy(dir, sp, n);
            dir[n] = '\0';
            nova_host_set_import_dir(&eval, dir);
        } else {
            nova_host_set_import_dir(&eval, ".");
        }
    }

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

/* CLI 는 스택 크기를 알 수 있으니 그 절반까지 재귀에 쓴다 (보통 8MB → 4MB) */
#define CLI_STACK_BYTES ((size_t)8 * 1024 * 1024)

#if defined(_WIN32)

typedef struct {
    int argc;
    char** argv;
    int exit_code;
} CliArgs;

static unsigned __stdcall cli_thread(void* p) {
    CliArgs* a = (CliArgs*)p;
    a->exit_code = run_cli(a->argc, a->argv);
    return 0;
}

/* 윈도우 메인 스레드는 스택이 1MB 뿐이라 재귀가 얕다. 8MB 스레드를 만들어 거기서 돌린다 */
int main(int argc, char** argv) {
    CliArgs a = {argc, argv, 1};
    uintptr_t h = _beginthreadex(NULL, (unsigned)CLI_STACK_BYTES, cli_thread, &a,
                                 CREATE_SUSPENDED | STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (!h) return run_cli(argc, argv); /* 못 만들면 기본 한도 (512KB) 로 */
    nova_host_set_max_stack(CLI_STACK_BYTES / 2);
    ResumeThread((HANDLE)h);
    WaitForSingleObject((HANDLE)h, INFINITE);
    CloseHandle((HANDLE)h);
    return a.exit_code;
}

#else

int main(int argc, char** argv) {
    struct rlimit rl;
    if (getrlimit(RLIMIT_STACK, &rl) == 0) {
        size_t bytes = CLI_STACK_BYTES;
        if (rl.rlim_cur != RLIM_INFINITY && rl.rlim_cur < (rlim_t)bytes) bytes = (size_t)rl.rlim_cur;
        nova_host_set_max_stack(bytes / 2);
    }
    return run_cli(argc, argv);
}

#endif
