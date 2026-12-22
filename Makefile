CC      := gcc
CFLAGS  := -std=c11 -Wall -Wextra -Isrc
LDFLAGS := -lm
SRCS    := $(wildcard src/*.c)
CORE_SRCS := $(filter-out src/main.c,$(SRCS))
TARGET  := nova
ASAN_BIN:= nova_asan
HOST_TEST_BIN := nova_host_test_asan
THREAD_TEST_BIN := nova_thread_test_tsan
BENCH_BIN := nova_bench

.PHONY: all asan asan-novm vm-diff vm-fuzz gc-stress depth-test test host-test thread-test regress spec-test benchmark clean

all: $(TARGET)

# 실행 파일은 최적화해서 만든다 (-O2 없으면 몇 배 느림)
$(TARGET): $(SRCS) src/*.h
	$(CC) $(CFLAGS) -O2 $(SRCS) $(LDFLAGS) -o $(TARGET)

asan: $(SRCS)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -g $(SRCS) $(LDFLAGS) -o $(ASAN_BIN)

# 바이트코드를 끈 판 (vm-diff 비교용: 원래 실행기만)
asan-novm: $(SRCS)
	$(CC) $(CFLAGS) -DNOVA_NO_VM -fsanitize=address,undefined -g $(SRCS) $(LDFLAGS) -o $(ASAN_BIN)_novm

# 바이트코드 판과 원래 실행기 판의 결과가 같은지
vm-diff: asan asan-novm
	python3 tests/vm_diff.py ./$(ASAN_BIN) ./$(ASAN_BIN)_novm

# 순환 수거기 시험: 객체를 만들 때마다 수거하는 빌드로 무작위 프로그램 비교 (쓰는 것을 잘못 풀면 ASan 이 잡는다)
gc-stress: asan-novm
	$(CC) $(CFLAGS) -DNOVA_GC_STRESS -fsanitize=address,undefined -g $(SRCS) $(LDFLAGS) -o $(ASAN_BIN)_gc
	python3 tests/vm_fuzz.py ./$(ASAN_BIN)_gc ./$(ASAN_BIN)_novm $(FUZZ_N) $(FUZZ_SEED)

# 재귀 깊이 (최적화 빌드)
depth-test: $(TARGET)
	@test "$$(./$(TARGET) tests/deep_recursion.nova | tr '\n' '|')" = "950 0 950 0|Maximum recursion depth exceeded|" && echo "deep recursion ok"

# 무작위 프로그램으로 두 판 비교 (FUZZ_N 개, FUZZ_SEED 시드)
FUZZ_N ?= 150
FUZZ_SEED ?= 1
vm-fuzz: asan asan-novm
	python3 tests/vm_fuzz.py ./$(ASAN_BIN) ./$(ASAN_BIN)_novm $(FUZZ_N) $(FUZZ_SEED)

test: asan host-test regress spec-test vm-diff vm-fuzz gc-stress depth-test
	@set -e
	@TMP_DIR=$$(mktemp -d); \
	trap 'rm -rf "$$TMP_DIR"' EXIT; \
	printf 'x = [1, 2, 3]\nif x[1] == 2:\n    print("ok_test")\n' > "$$TMP_DIR/ok.nova"; \
	./$(ASAN_BIN) "$$TMP_DIR/ok.nova" > "$$TMP_DIR/ok.out" 2> "$$TMP_DIR/ok.err" || { echo "[FAIL] ok.nova failed"; cat "$$TMP_DIR/ok.err"; exit 1; }; \
	grep -q "ok_test" "$$TMP_DIR/ok.out" || { echo "[FAIL] ok.out mismatch:"; cat "$$TMP_DIR/ok.out"; exit 1; }; \
	printf 'bad = [1, 2\ny = 10\nprint(y)\n' > "$$TMP_DIR/parse_err.nova"; \
	if ./$(ASAN_BIN) "$$TMP_DIR/parse_err.nova" > "$$TMP_DIR/parse_err.out" 2> "$$TMP_DIR/parse_err.log"; then \
		echo "[FAIL] expected non-zero on parse_err"; exit 1; \
	fi; \
	grep -q "Parse error" "$$TMP_DIR/parse_err.log" || { echo "[FAIL] missing Parse error:"; cat "$$TMP_DIR/parse_err.log"; exit 1; }; \
	printf 'if True:\n    \tx = 1\n' > "$$TMP_DIR/mixed_indent.nova"; \
	if ./$(ASAN_BIN) "$$TMP_DIR/mixed_indent.nova" > "$$TMP_DIR/indent.out" 2> "$$TMP_DIR/indent.log"; then \
		echo "[FAIL] expected non-zero on mixed_indent"; exit 1; \
	fi; \
	grep -q "Invalid mixed indentation" "$$TMP_DIR/indent.log" || { echo "[FAIL] missing Invalid mixed indentation:"; cat "$$TMP_DIR/indent.log"; exit 1; }; \
	echo "All tests passed under ASan/UBSan/LSan!"

host-test: $(HOST_TEST_BIN)
	./$(HOST_TEST_BIN)

$(HOST_TEST_BIN): $(CORE_SRCS) tests/host_api.c
	$(CC) $(CFLAGS) -fsanitize=address,undefined -g $(CORE_SRCS) tests/host_api.c $(LDFLAGS) -o $@

# 파싱 결과 하나를 여러 스레드에서 동시에 실행 (ThreadSanitizer 가 필요하다)
thread-test: $(THREAD_TEST_BIN)
	./$(THREAD_TEST_BIN)

$(THREAD_TEST_BIN): $(CORE_SRCS) tests/thread_shared_program.c
	$(CC) $(CFLAGS) -fsanitize=thread -g -O1 $(CORE_SRCS) tests/thread_shared_program.c $(LDFLAGS) -pthread -o $@

regress: asan
	python3 tests/regress.py ./$(ASAN_BIN)

spec-test: asan
	python3 tests/spec_examples.py ./$(ASAN_BIN) docs/spec-v0.4.2.md

benchmark: $(BENCH_BIN)
	python3 benchmarks/run.py --nova ./$(BENCH_BIN)

$(BENCH_BIN): $(SRCS) src/*.h
	$(CC) $(CFLAGS) -O2 $(SRCS) $(LDFLAGS) -o $(BENCH_BIN)

clean:
	rm -f $(TARGET) $(ASAN_BIN) $(ASAN_BIN)_novm $(HOST_TEST_BIN) $(THREAD_TEST_BIN) $(BENCH_BIN)
