"""바이트코드(VM) 판과 원래 실행기 판의 결과가 같은지 비교한다.
python3 tests/vm_diff.py ./nova_asan ./nova_asan_novm   (make vm-diff)

- tests/regress.py 의 모든 프로그램
- 그 프로그램을 함수 하나로 감싼 판 (함수 몸체가 바이트코드로 돌도록)
- 아래 VM 전용 프로그램
을 두 실행기로 돌려 출력 · 오류 · 종료 코드가 같은지 본다. --max-steps 도 몇 가지로 돌려
문장 수 세기(단계 한도)와 멈춘 줄이 같은지 본다. 새니타이저 오류가 나면 실패 */
"""
import os, re, subprocess, sys, tempfile, shutil, atexit

VM, OLD = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
HERE = os.path.dirname(os.path.abspath(__file__))
TMP = tempfile.mkdtemp(prefix='nova_vmdiff_')
atexit.register(shutil.rmtree, TMP, ignore_errors=True)

# regress.py 의 테스트 목록만 가져온다 (실행 부분 앞까지)
src = open(os.path.join(HERE, 'regress.py'), encoding='utf-8').read()
src = src[:src.index('\nfails = 0')]
ns = {'__name__': 'vm_diff_import'}
sys_argv = sys.argv
sys.argv = ['regress.py', VM]
exec(compile(src, 'regress.py', 'exec'), ns)
sys.argv = sys_argv
programs = [(name, code, args) for (name, code, _e, _err, args, _c) in ns['T']]
open(os.path.join(TMP, 'helper_mod.nova'), 'w').write(open(os.path.join(ns['TMP'], 'helper_mod.nova')).read())

def wrap(code):
    body = "\n".join("    " + line if line.strip() else line for line in code.split("\n"))
    return "make __vm_main():\n" + body + "\n    pass\n__vm_main()\n"

P = []
def p(name, code):
    P.append((name, code, ()))

# 대입 전에 읽으면 바깥(전역) 값
p("read_before_assign", "x = 10\nmake f():\n    y = x\n    x = 5\n    return y + x\nprint(f())\nprint(x)")
p("read_before_assign_loop", "t = 100\nmake f():\n    out = []\n    for i in range(3):\n        push(out, t)\n        t = i\n    return out\nprint(f())")
p("compound_before_assign", "n = 7\nmake f():\n    n += 1\n    return n\nprint(f(), n)")
p("undefined_local", "make f():\n    if False:\n        z = 1\n    return z\nprint(f())")
# 원래 실행기로 도는 문장이 지역 변수를 만든다
p("fallback_creates_local", "make f():\n    a, b = 1, 2\n    a = a + 10\n    return a + b\nprint(f())")
p("fallback_then_vm", "make f():\n    for k, v in [[1, 2], [3, 4]]:\n        s = k + v\n    return s + k\nprint(f())")
p("try_break_continue", "make f():\n    out = []\n    for i in range(6):\n        try:\n            if i == 1:\n                continue\n            if i == 4:\n                break\n            push(out, i)\n        catch e:\n            pass\n    return out\nprint(f())")
p("while_try_break", "make f():\n    i = 0\n    while i < 10:\n        i += 1\n        try:\n            if i == 3:\n                break\n        catch e:\n            pass\n    return i\nprint(f())")
p("return_in_try", "make f():\n    for i in range(5):\n        try:\n            if i == 2:\n                return i * 10\n        catch e:\n            pass\n    return -1\nprint(f())")
p("break_outside_loop", "make f():\n    break\nf()\nprint('after')")
p("continue_outside_loop", "make f():\n    try:\n        continue\n    catch e:\n        print('caught', e)\nf()")
# 클로저 · 람다
p("closure_reads_later", "make f():\n    g = lambda: v\n    v = 3\n    return g()\nprint(f())")
p("closure_unassigned", "v = 'global'\nmake f():\n    g = lambda: v\n    r = g()\n    v = 'local'\n    return [r, g()]\nprint(f())")
p("closure_loop_var", "make f():\n    fs = []\n    for i in range(3):\n        push(fs, lambda: i)\n    return [fs[0](), fs[2]()]\nprint(f())")
p("nested_def", "make outer(a):\n    make inner(b):\n        return a + b\n    c = inner(2)\n    return c * 2\nprint(outer(5))")
# CoW · 컨테이너
p("cow_index_assign", "make f():\n    a = [1, 2]\n    b = a\n    b[0] = 9\n    return [a, b]\nprint(f())")
p("cow_dict_assign", "make f():\n    a = {'k': 1}\n    b = a\n    b['k'] = 2\n    b['n'] += 0 if False else 0\n    return [a, b]\nprint(f())")
p("dict_iter_mutate", "make f():\n    d = {'a': 1, 'b': 2}\n    for k in d:\n        d[k + k] = 0\n    return d\nprint(f())")
p("list_iter_mutate", "make f():\n    xs = [1, 2, 3]\n    for x in xs:\n        push(xs, x)\n    return xs\nprint(f())")
p("string_iter", "make f():\n    out = ''\n    for ch in '한글abc':\n        out = ch + out\n    return out\nprint(f())")
p("index_kinds", "make f():\n    xs = [10, 20, 30]\n    d = {'a': 5, 1: 'one'}\n    i = 2\n    s = 'hey'\n    return [xs[0], xs[-1], xs[i], d['a'], d[1], s[1]]\nprint(f())")
p("index_errors", "make f():\n    xs = [1]\n    try:\n        print(xs[5])\n    catch e:\n        print(e)\n    d = {}\n    try:\n        print(d['nope'])\n    catch e:\n        print(e)\n    n = 3\n    try:\n        print(n[0])\n    catch e:\n        print(e)\nf()")
p("string_plus_eq", "make f():\n    s = ''\n    for i in range(5):\n        s += str(i)\n    t = [1]\n    t += [2]\n    return [s, t]\nprint(f())")
# 연산 · 오류 줄 번호
p("arith_errors", "make f(a, b):\n    x = a + 1\n    return x / b\nprint(f(1, 2))\nprint(f(1, 0))")
p("type_error_line", "make f():\n    a = 1\n    b = 'x'\n    c = a - b\n    return c\nf()")
p("cmp_mixed", "make f(a, b):\n    if a < b:\n        return 'lt'\n    return 'ge'\nprint(f(1, 2), f('b', 'a'), f([1, 2], [1, 3]))\nprint(f(1, 'a'))")
p("eq_mixed", "make f(a, b):\n    return [a == b, a != b]\nprint(f(1, 1), f(1, '1'), f(None, None), f([1], [1]))")
p("and_or", "make f(a, b):\n    return [a and b, a or b, not a]\nprint(f(0, 5), f(3, 0), f('', 'x'))")
p("unary", "make f(x):\n    return [-x, +x, ~x, not x]\nprint(f(5))\nprint(f('s'))")
p("nan_cmp", "make f():\n    n = num('nan')\n    return [n < 1, n == n, n != n]\nprint(f())")
p("mod_signs", "make f():\n    return [7 % 3, -7 % 3, 7 % -3, 7.5 % 2, 5 // 2, -5 // 2]\nprint(f())")
# 함수 호출
p("recursion_limit", "make f(n):\n    return f(n + 1)\nf(0)")
p("defaults_varargs", "make f(a, b=2, *rest, **kw):\n    return [a, b, rest, kw]\nmake g(x):\n    return f(x) + f(x, 5, 6, 7, k=1)\nprint(g(1))")
p("wrong_arity", "make f(a, b):\n    return a + b\nmake g():\n    return f(1)\ng()")
p("call_non_function", "make g():\n    x = 5\n    return x(1)\ng()")
p("undefined_function", "make g():\n    return nope(1)\ng()")
p("shadow_builtin", "make len(x):\n    return 99\nmake g():\n    return len([1, 2])\nprint(g())")
p("dup_param", "make f(a, a):\n    return a\nprint(f(1, 2))")
# 클래스 · 메서드
p("methods", "class V:\n    make init(self, x):\n        self.x = x\n    make add(self, o):\n        return V(self.x + o.x)\n    make get(self):\n        return self.x\nmake run():\n    v = V(1)\n    for i in range(5):\n        v = v.add(V(i))\n    return v.get()\nprint(run())")
p("prop_shadows_method", "class A:\n    make init(self):\n        self.f = lambda k: k * 2\n    make f(self, k):\n        return -1\nmake run():\n    a = A()\n    return a.f(21)\nprint(run())")
p("self_reassign", "class A:\n    make init(self):\n        self.v = 1\n    make m(self):\n        self = None\n        return 5\nmake run():\n    a = A()\n    return [a.m(), a.v]\nprint(run())")
p("method_on_list", "make run():\n    xs = [3, 1]\n    xs.push(2)\n    s = 'abc'\n    return [xs, s.upper(), xs.sort()]\nprint(run())")
p("inheritance", "class A:\n    make hi(self):\n        return 'A'\nclass B(A):\n    make hi(self):\n        return 'B' + super().hi()\nmake run():\n    b = B()\n    return b.hi()\nprint(run())")
p("prop_compound", "class C:\n    make init(self):\n        self.n = 1\n        self.s = 'a'\nmake run():\n    c = C()\n    c.n += 4\n    c.s += 'b'\n    c.z = c.n * 2\n    return [c.n, c.s, c.z]\nprint(run())")
p("prop_errors", "make run():\n    x = 5\n    try:\n        x.y = 1\n    catch e:\n        print(e)\n    try:\n        print(x.y)\n    catch e:\n        print(e)\nrun()")
# const · global 이 있는 함수는 원래 실행기로
p("const_in_func", "make f():\n    const K = 3\n    try:\n        K = 4\n    catch e:\n        print(e)\n    return K\nprint(f())")
p("global_in_func", "g = 1\nmake f():\n    global g\n    for i in range(3):\n        g += i\n    return g\nprint(f(), g)")
p("const_top_loop", "const LIM = 3\ntotal = 0\nfor i in range(LIM):\n    total += i\nprint(total)\ntry:\n    for i in range(2):\n        LIM = 9\ncatch e:\n    print(e)")
# 맨 위 반복문
p("top_while", "i = 0\nacc = []\nwhile i < 5:\n    i += 1\n    if i == 2:\n        continue\n    if i == 4:\n        break\n    push(acc, i)\nprint(acc, i)")
p("top_for_vars", "for i in range(3):\n    pass\nprint(i)\nfor ch in 'ab':\n    last = ch\nprint(ch, last)")
p("top_for_return_err", "for i in range(3):\n    return 5\nprint('x')")
p("range_args", "make f():\n    out = []\n    for i in range(10, 0, -3):\n        push(out, i)\n    for j in range(2.7):\n        push(out, j)\n    return out\nprint(f())")
p("range_errors", "make f():\n    for i in range(1, 5, 0):\n        pass\nf()\nmake g():\n    for i in range('a'):\n        pass\ng()")
p("for_bad_iter", "make f():\n    for x in 5:\n        pass\nf()")
p("deep_nesting_loops", "make f():\n    t = 0\n    for a in range(3):\n        for b in range(3):\n            i = 0\n            while i < 3:\n                i += 1\n                if (a + b + i) % 2 == 0:\n                    continue\n                t += a * b * i\n    return t\nprint(f())")
p("many_locals", "make f():\n" + "".join(f"    v{i} = {i}\n" for i in range(70)) + "    return v0 + v35 + v69\nprint(f())")
p("index_set_listcomp_order", "make f():\n    xs = [0, 0, 0, 0]\n    i = 1\n    xs[i] = [i for i in range(3)]\n    d = {}\n    k = 'a'\n    d[k] = [k for k in ['z']]\n    return [xs, i, d, k]\nprint(f())")
p("index_set_fast", "make f():\n    xs = [1, 2, 3]\n    ys = xs\n    d = {'a': 1}\n    e = d\n    i = 0\n    xs[i] = 10\n    xs[-1] = 30\n    d['a'] = 5\n    d['b'] = 6\n    d[2] = 'n'\n    return [xs, ys, d, e]\nprint(f())")
p("index_set_errors", "make f():\n    xs = [1]\n    try:\n        xs[5] = 1\n    catch e:\n        print(e)\n    s = 'abc'\n    try:\n        s[0] = 'x'\n    catch e:\n        print(e)\n    d = {}\n    k = [1]\n    try:\n        d[k] = 1\n    catch e:\n        print(e)\nf()")
p("class_ctor_paths", "class A:\n    pass\nclass B:\n    make init(self, x, y=2):\n        self.s = x + y\nclass C(B):\n    pass\nclass D:\n    make init(self):\n        throw 'bad'\nmake f():\n    a = A()\n    b = B(1)\n    c = C(1, 5)\n    try:\n        A(1)\n    catch e:\n        print(e)\n    try:\n        D()\n    catch e:\n        print(e)\n    try:\n        B()\n    catch e:\n        print(e)\n    return [b.s, c.s]\nprint(f())")
p("undefined_order", "make f():\n    if False:\n        a = 1\n        b = 2\n        k = []\n    return a + b\nf()\nmake g():\n    if False:\n        k = []\n        v = 1\n    k[0] = v\ng()")
p("unary_inner_error", "make f():\n    x = [1]\n    return -(x[5])\nf()")
p("finally_in_func", "make f():\n    out = []\n    for i in range(4):\n        try:\n            if i == 2:\n                break\n            push(out, i)\n        finally:\n            push(out, 'f')\n    try:\n        return out\n    finally:\n        push(out, 'end')\nprint(f())")
p("nonlocal_in_vm", "make outer():\n    n = 0\n    make inc():\n        nonlocal n\n        for i in range(3):\n            n += i\n    inc()\n    inc()\n    return n\nprint(outer())")
p("dictcomp_del_in_func", "make f(xs):\n    d = {str(x): x * x for x in xs if x > 1}\n    del d['2']\n    ys = xs\n    del ys[0]\n    return [d, xs, ys]\nprint(f([1, 2, 3]))")
p("v065_all", 'print("x", "y", sep="-", end="!\\n")\nprint(1, 2, sep="")\nprint("no newline ", end="")\nprint("done")\nprint(round(1234.567, -2), round(-1250, -2), round(2.345, 2))\nprint("한글 abc".split(""), " a  b\\tc\\n".split(), "a-b-c".split("-", 1), split("a,b", ","), "".split(), "a b".split(" ", 0))\nx = None\nprint(x is None, x is not None, 1 is 1, [1] is [1], "a" is "b", not x is None)\na = b = c = 3\nb += 1\nprint(a, b, c)\np = q = []\np.push(1)\nprint(p, q)\nn = 2\nn ^= 3\nn **= 2\nprint(n, 2 ** 3 ** 2, -2 ** 2)\nif n > 5: print("one line")\nelse: print("no")\nfor i in range(3): print(i, end=" ")\nprint()\nmake dbl(v): return v * 2\nprint(dbl(4))\nwhile n > 60: n -= 1\nprint(n)\nmake kind(v):\n    match v:\n        case 1 | 2: return "small"\n        case _ if v > 100: return "huge"\n        case 50 if False: return "never"\n        case _: return "other"\nprint(kind(1), kind(500), kind(50), kind(7))\nclass Car:\n    count = 0\n    wheels = 4\n    label = "car" + str(wheels)\n    parts = []\n    make init(self, name):\n        self.name = name\n        Car.count += 1\n        self.parts.push(name)\n        Car.log = "last " + name\nclass Truck(Car):\n    wheels = 6\na = Car("a")\nt = Truck("t")\nprint(Car.count, Truck.count, a.wheels, t.wheels, Car.label, a.parts, t.parts, Car.parts, Car.log)\na.wheels = 3\na.count += 10\nprint(a.wheels, Car.wheels, a.count, Car.count)\nCar.parts.push("z")\nCar.parts += ["y"]\nprint(Car.parts, t.parts)\nclass Empty: pass\ne = Empty()\ne.items = [1]\ne.items += [2]\ne.s = "a"\ne.s += "b"\nd = {"k": [1], "s": "x"}\nd["k"] += [2]\nd["s"] += "y"\nxs = ["a"]\nxs[0] += "b"\nprint(e.items, e.s, d, xs)\nclass Single:\n    inst = None\n    make get(): \n        if Single.inst is None: Single.inst = Single()\n        return Single.inst\nprint(Single.get() is Single.get(), Single() is Single())\nxs = [3, 1]\nys = xs\nxs.extend([2])\nxs.extend("ab")\nxs.extend(xs)\nprint(xs, ys)\nd = {"a": 1}\nf = d\nd.update({"b": 2, "a": 9})\nprint(d, f, d.copy(), xs.copy() == xs)\nprint(ord("가"), chr(44032), ord("a"), chr(128077), list("한a"), list({"k": 1}), reversed([1, 2]), "abc".reversed(), sorted("cab"), max("ab"), min({"z": 1, "b": 2}))\nprint(int(3.9), int(-3.9), int("12"), int(" 7 "), bool([]), bool("x"), int(True))\nfor i, ch in enumerate("ab"):\n    print(i, ch)\nmake update(dt): return dt + 1\nmake copy(x): return "mine"\nprint(update(1), copy(3), {"a": 1}.update({"b": 1}))\nis_ok = 1\nis = 2\nprint(is_ok, is, is is 2)\nfor bad in ["a", 1]:\n    try:\n        print("n: " + bad)\n    catch err:\n        print(err)\n')
p("listcomp_in_func", "make f(n):\n    sq = [x * x for x in range(n) if x % 2 == 0]\n    return [sq, x]\nprint(f(6))")
p("fstring_in_func", "make f(name, n):\n    return f'{name}:{n:.2f}'\nprint(f('a', 3))")
p("match_in_func", "make f(x):\n    match x:\n        case 1:\n            return 'one'\n        case _:\n            return 'other'\nprint(f(1), f(5))")

programs += [(n, c, a) for (n, c, a) in P]
all_programs = []
for name, code, args in programs:
    all_programs.append((name, code, args))
    all_programs.append((name + "__wrapped", wrap(code), args))

def run(binary, path, args):
    try:
        r = subprocess.run([binary, *args, path], capture_output=True, text=True,
                           encoding="utf-8", errors="replace", timeout=20, cwd=TMP)
        return r.stdout, r.stderr, r.returncode
    except subprocess.TimeoutExpired:
        return "", "TIMEOUT", -9

LEAK_RE = re.compile(r"=+\n==\d+==ERROR: LeakSanitizer.*", re.S)

def split_leak(res):
    """누수 보고는 따로 떼어 '있다 / 없다' 만 비교한다 (순환 참조 누수는 원래 실행기에도 있고 크기만 다를 수 있다)"""
    out, err, rc = res
    leak = bool(LEAK_RE.search(err))
    err = LEAK_RE.sub("", err)
    if leak and rc == 1 and not err.strip().endswith("passed"):
        rc = "leak-exit"
    return (out, err, rc), leak

def bad(se):
    return "Sanitizer" in se or ("runtime error:" in se and ".c:" in se) or "TIMEOUT" in se

fails = 0
checked = 0
for name, code, args in all_programs:
    path = os.path.join(TMP, re.sub(r"[^A-Za-z0-9_]", "_", name) + ".nova")
    open(path, "w", newline="").write(code + ("" if code.endswith("\n") else "\n"))
    variants = [list(args)]
    if not args:
        variants += [["--max-steps", "37"], ["--max-steps", "400"]]
    for a in variants:
        rv, vleak = split_leak(run(VM, path, a))
        ro, oleak = split_leak(run(OLD, path, a))
        checked += 1
        if rv != ro or bad(rv[1]) or (vleak and not oleak):
            fails += 1
            print(f"DIFF {name} {a}\n  vm : rc={rv[2]} out={rv[0][-300:]!r} err={rv[1][-300:]!r}"
                  f"\n  old: rc={ro[2]} out={ro[0][-300:]!r} err={ro[1][-300:]!r}")
print(f"\n{checked - fails}/{checked} identical (vm vs tree-walker)")
sys.exit(1 if fails else 0)
