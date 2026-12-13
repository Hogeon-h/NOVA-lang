"""NOVA 회귀 테스트: python3 tests/regress.py ./nova_asan  (make regress)
각 항목: 이름, 코드, 기대 출력 (None 이면 출력은 안 봄), 기대 오류 문자열"""
import subprocess, sys, os, tempfile
BIN = sys.argv[1] if len(sys.argv) > 1 else './nova_asan'
TMP = tempfile.mkdtemp(prefix='nova_regress_')
T = []
def t(name, code, expect, err=None, args=()):
    T.append((name, code, expect, err, args))

t("arith", 'print(1 + 2 * 3, 7 // 2, 7 % 3, 2 ^ 10, 7 / 2)', "7 3 1 1024 3.5")
t("compound", 'x = 10\nx += 5\nx -= 3\nx *= 2\nx /= 4\nprint(x)\ny = 17\ny //= 5\nprint(y)\nz = 17\nz %= 5\nprint(z)', "6\n3\n2")
t("compound_list", 'a = [1, 2]\na[0] *= 10\na[1] += 1\nprint(a)', "[10, 3]")
t("strings", 's = "Hello"\nprint(upper(s), lower(s), len(s), s + " W")', "HELLO hello 5 Hello W")
t("str_funcs", 'print(split("a,b,c", ","), join(["x","y"], "-"), trim("  q  "), replace("aXa", "X", "b"))', '["a", "b", "c"] x-y q aba')
t("str_num", 'print(str(3) + "!", num("4.5") + 1)', "3! 5.5")
t("if_elif", 'x = 5\nif x > 10:\n    print("big")\nelif x > 3:\n    print("mid")\nelse:\n    print("small")', "mid")
t("while_break", 'i = 0\nwhile True:\n    i += 1\n    if i == 3:\n        continue\n    if i > 5:\n        break\n    print(i)', "1\n2\n4\n5")
t("for_range", 'for i in range(3):\n    print(i)', "0\n1\n2")
t("for_range2", 'for i in range(1, 4):\n    print(i)', "1\n2\n3")
t("for_to", 'for i in 1 to 3:\n    print(i)', "1\n2\n3")
t("for_list", 'for x in ["a", "b"]:\n    print(x)', "a\nb")
t("for_in_func", 'make f(n):\n    s = 0\n    for i in range(n):\n        s += i\n    return s\nprint(f(5))', "10")
t("func_default", 'make g(a, b=2):\n    return a + b\nprint(g(1), g(1, 5))', "3 6")
t("func_kw", 'make g(a, b=2, c=3):\n    return a * 100 + b * 10 + c\nprint(g(1, c=9))', "129")
t("recursion", 'make fib(n):\n    if n < 2:\n        return n\n    return fib(n - 1) + fib(n - 2)\nprint(fib(15))', "610")
t("lambda", 'f = lambda x: x * 2\nprint(f(21))', "42")
t("lambda_closure", 'make adder(k):\n    return lambda x: x + k\na5 = adder(5)\nprint(a5(10))', "15")
t("lambda_sort", 'print(sorted([3, 1, 2]))', "[1, 2, 3]")
t("ternary", 'x = 3\nprint("odd" if x % 2 == 1 else "even")', "odd")
t("closure_counter", 'make counter():\n    n = [0]\n    make inc():\n        n[0] += 1\n        return n[0]\n    return inc\nc = counter()\nc()\nprint(c())', "2")
t("global_push", 'w = []\nmake f(x):\n    push(w, x)\nf(1)\nf(2)\nprint(w)', "[1, 2]")
t("global_kw", 'n = 0\nmake bump():\n    global n\n    n += 1\nbump()\nbump()\nprint(n)', "2")
t("list_ops", 'a = [3, 1, 2]\npush(a, 5)\nprint(pop(a), a, len(a), contains(a, 1), index(a, 2))\ninsert(a, 0, 9)\nprint(a)\nremove(a, 9)\nprint(a, reverse([1,2,3]), sum([1,2,3]), max([4,7]), min([4,7]))', "5 [3, 1, 2] 3 True 2\n[9, 3, 1, 2]\n[3, 1, 2] [3, 2, 1] 6 7 4")
t("cow", 'a = [1, 2]\nb = a\npush(b, 3)\nprint(a, b)', "[1, 2] [1, 2, 3]")
t("in_op", 'print(2 in [1, 2], "x" in ["y"], not (3 in [1]))', "True False True")
t("slice_neg", 'a = [1, 2, 3, 4]\nprint(a[-1], slice(a, 1, 3))', "4 [2, 3]")
t("nested_list", 'm = [[1, 2], [3, 4]]\nm[1][0] = 9\nprint(m)', "[[1, 2], [9, 4]]")
t("bool_none", 'print(True and False, True or False, not True, None)', "False True False None")
t("type_fn", 'print(type(1), type("a"), type([]), type(None))', "number string list none")
t("class_basic", 'class Car:\n    make init(self, name, speed):\n        self.name = name\n        self.speed = speed\n    make boost(self, n):\n        self.speed += n\n        return self.speed\nc = Car("ORN", 300)\nprint(c.name, c.boost(10), c.speed)', "ORN 310 310")
t("class_two_instances", 'class P:\n    make init(self, v):\n        self.v = v\na = P(1)\nb = P(2)\na.v = 5\nprint(a.v, b.v)', "5 2")
t("class_method_ref", 'class P:\n    make init(self):\n        self.items = []\n    make add(self, x):\n        push(self.items, x)\np = P()\np.add(1)\np.add(2)\nprint(p.items)', "[1, 2]")
t("class_in_list", 'class P:\n    make init(self, v):\n        self.v = v\nps = [P(1), P(2)]\nfor p in ps:\n    print(p.v)', "1\n2")
t("class_loop_leak", 'class P:\n    make init(self, v):\n        self.v = v\n    make get(self):\n        return self.v\ni = 0\ns = 0\nwhile i < 300:\n    p = P(i)\n    s += p.get()\n    i += 1\nprint(s)', "44850")
t("try_catch", 'try:\n    x = 1 / 0\ncatch e:\n    print("caught")\nprint("after")', "caught\nafter")
t("try_catch_undef", 'try:\n    print(nope)\ncatch e:\n    print("err:", type(e))\nprint("go")', "err: string\ngo")
t("try_nested_func", 'make bad():\n    return [1][5]\ntry:\n    bad()\ncatch:\n    print("ok")\nprint("next")', "ok\nnext")
t("try_no_err", 'try:\n    print("fine")\ncatch e:\n    print("no")', "fine")
t("div_zero", 'print(1 / 0)', None, "error")
t("undef", 'print(nope)', None, "Undefined")
t("parse_err", 'x = (1 + \nprint(2)', None, "Parse error")
t("deep_recursion", 'make r(n):\n    if n == 0:\n        return 0\n    return 1 + r(n - 1)\nprint(r(5000))', None, None)
t("string_index", 's = "abc"\nprint(s[1], s[-1])', "b c")
t("round_abs", 'print(round(2.567, 2), abs(-3), floor(2.7), ceil(2.1))', "2.57 3 2 3")
t("unique_count", 'print(unique([1,1,2]), count([1,1,2], 1))', "[1, 2] 2")
t("str_repeat_find", 'print(repeat("ab", 3), find("hello", "l"), starts_with("abc", "a"), ends_with("abc", "c"))', "ababab 2 True True")
t("print_multi", 'print("a", 1, [1, "b"], True)', 'a 1 [1, "b"] True')
t("empty_func", 'make f():\n    pass\nprint(f())', "None")
t("comment_blank", '# c\n\nx = 1  # trailing\n\nprint(x)', "1")
t("crlf", 'x = 1\r\nif x == 1:\r\n    print("ok")\r\n', "ok")
t("while_in_func_return", 'make f():\n    i = 0\n    while True:\n        i += 1\n        if i == 4:\n            return i\nprint(f())', "4")
t("lambda_in_list", 'fs = [lambda x: x + 1, lambda x: x * 2]\nprint(fs[0](3), fs[1](3))', "4 6")
t("kwargs_star", 'make f(*a):\n    return len(a)\nprint(f(1, 2, 3))', None, None)

t("cow_nested_alias", 'm = [[1, 2], [3]]\nb = m\nm[0][0] = 7\npush(m[1], 4)\nprint(m, b)', "[[7, 2], [3, 4]] [[1, 2], [3]]")
t("cow_prop_index", 'class P:\n    make init(self):\n        self.v = [1, 2]\np = P()\np.v[0] += 10\nsort(p.v)\nprint(p.v)', "[2, 11]")
t("instance_shared", 'class P:\n    make init(self):\n        self.items = []\na = P()\nb = a\npush(a.items, 1)\nprint(b.items)', "[1]")
t("temp_instance_push", 'class P:\n    make init(self):\n        self.items = []\npush(P().items, 1)\nprint("ok")', "ok")
t("nested_in_func", 'grid = [[0, 0], [0, 0]]\nmake mark(r, c):\n    grid[r][c] = 1\nmark(1, 0)\nprint(grid)', "[[0, 0], [1, 0]]")
t("list_of_obj_prop", 'class C:\n    make init(self):\n        self.laps = []\ncars = [C(), C()]\npush(cars[1].laps, 90.5)\nprint(cars[0].laps, cars[1].laps)', "[] [90.5]")
t("recursion_limit_caught", 'make f(n):\n    return 0 if n == 0 else 1 + f(n - 1)\ntry:\n    f(100000)\ncatch e:\n    print(e)\nprint(f(50))', "Maximum recursion depth exceeded\n50")
t("error_then_continue_host", 'x = 1\nprint(x)', "1")
t("print_err_arg_no_output", 'try:\n    print("a", nope)\ncatch:\n    pass\nprint("b")', "b")
t("lambda_default", 'f = lambda x, y=2: x * y\nprint(f(3), f(3, 3))', "6 9")
t("lambda_escape_loop", 'fs = []\nfor i in range(3):\n    push(fs, lambda x: x + 1)\nprint(fs[2](1))', "2")
t("class_escape", 'make mk():\n    class Q:\n        make init(self, v):\n            self.v = v\n    return Q\nQ = mk()\nprint(Q(4).v)', "4")

t("multiline_call", 'make f(a, b, c=3):\n    return a + b + c\nx = f(1,\n      2,\n      c=10)\nprint(x)\nl = [\n    1,\n    2,  # c\n\n    3,\n]\nprint(l)\nif x > 1:\n    print(f(1,\n        1))\n    print("in")\ns = ("a" +\n  "b")\nprint(s)', "13\n[1, 2, 3]\n5\nin\nab")
t("multiline_unclosed", 'x = (1 +\n', None, "Parse error")
t("step_limit_loop", 'while True:\n    pass', None, "Step limit exceeded", ("--max-steps", "100000"))
t("step_limit_try", 'while True:\n    try:\n        x = 1\n    catch:\n        pass', None, "Step limit exceeded", ("--max-steps", "100000"))
t("step_limit_ok", 's = 0\nfor i in range(1000):\n    s += i\nprint(s)', "499500", None, ("--max-steps", "100000"))
t("lazy_range_big", 'n = 0\nfor i in range(1000000000):\n    n += 1\n    if n == 3:\n        break\nprint(n)', "3")
t("lazy_range_step", 'r = []\nfor i in range(10, 0, -3):\n    push(r, i)\nprint(r)\nfor i in range(2, 5):\n    print(i)', "[10, 7, 4, 1]\n2\n3\n4")
t("lazy_range_return", 'make f():\n    for i in range(100):\n        if i == 7:\n            return i\nprint(f())', "7")
t("range_list_cap", 'x = range(1000000000)', None, "too large")
t("range_list_ok", 'print(range(3), len(range(0, 10, 2)))', "[0, 1, 2] 5")
fails = 0
for name, code, expect, err, args in T:
    p = os.path.join(TMP, f"{name}.nova")
    open(p, "w", newline="").write(code + ("" if code.endswith("\n") else "\n"))
    try:
        r = subprocess.run([BIN, *args, p], capture_output=True, text=True, timeout=10)
        out, se, rc = r.stdout.strip(), r.stderr, r.returncode
    except subprocess.TimeoutExpired:
        out, se, rc = "", "TIMEOUT", -9
    san = ("Sanitizer" in se) or ("runtime error:" in se and ".c:" in se)
    ok = True
    if san or rc < 0 or "TIMEOUT" in se: ok = False
    elif expect is not None and out != expect: ok = False
    elif err is not None and err not in se and err not in out: ok = False
    elif expect is not None and rc != 0: ok = False
    if not ok:
        fails += 1
        print(f"FAIL {name} rc={rc}\n  want: {expect!r} {err or ''}\n  got:  {out!r}\n  err:  {se.strip()[:400]!r}")
    elif expect is None and err is None:
        print(f"info {name} rc={rc} out={out[:60]!r} err={se.strip()[:120]!r}")
print(f"\n{len(T)-fails}/{len(T)} passed")
sys.exit(1 if fails else 0)
