"""무작위 NOVA 프로그램으로 바이트코드(VM) 판과 원래 실행기 판을 비교한다.
python3 tests/vm_fuzz.py ./nova_asan ./nova_asan_novm [개수] [시드]   (make vm-fuzz)

함수 · 반복문 · 조건 · try/finally · 클로저 · nonlocal · 리스트 · dict · 객체 · 인덱스 대입 · del 을 섞은
프로그램을 만들어 두 실행기의 출력 · 오류 · 종료 코드가 같은지 본다 (단계 한도도 섞음).
새니타이저 오류가 나면 실패 */
"""
import os, random, re, subprocess, sys, tempfile, shutil, atexit

VM, OLD = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
COUNT = int(sys.argv[3]) if len(sys.argv) > 3 else 300
SEED = int(sys.argv[4]) if len(sys.argv) > 4 else 1
TMP = tempfile.mkdtemp(prefix="nova_vmfuzz_")
atexit.register(shutil.rmtree, TMP, ignore_errors=True)


class Gen:
    def __init__(self, rnd):
        self.r = rnd
        self.funcs = []

    def name(self, scope):
        return self.r.choice(scope) if scope and self.r.random() < 0.85 else self.r.choice(["g", "h", "z", "q"])

    def atom(self, scope):
        c = self.r.random()
        if c < 0.35:
            return self.name(scope)
        if c < 0.6:
            return str(self.r.choice([0, 1, 2, 3, 7, -1, 10, 0.5, 100]))
        if c < 0.7:
            return self.r.choice(['"a"', '"bc"', '""', '"x1"'])
        if c < 0.75:
            return self.r.choice(["True", "False", "None"])
        if c < 0.82:
            return "[" + ", ".join(self.expr(scope, 2) for _ in range(self.r.randint(0, 3))) + "]"
        if c < 0.88:
            return "{" + ", ".join(f'"{k}": {self.expr(scope, 2)}' for k in self.r.sample("abcd", self.r.randint(0, 3))) + "}"
        if c < 0.94 and self.funcs:
            f, n = self.r.choice(self.funcs)
            return f"{f}(" + ", ".join(self.expr(scope, 2) for _ in range(n)) + ")"
        a, b = self.name(scope), self.name(scope)
        return self.r.choice([f"len({a})", f"str({a})", f"abs({a})", f"min({a}, {b})", f"max({a}, {b}, 2)", f"max([{a}, {b}])",
                              f"round({a}, {b})", f"floor({a} / 3)", f"ceil({a})", f"type({a})", f"min({a})", f"len([{a}, {b}])"])

    def expr(self, scope, depth=0):
        if depth > 2 or self.r.random() < 0.35:
            return self.atom(scope)
        c = self.r.random()
        a, b = self.expr(scope, depth + 1), self.expr(scope, depth + 1)
        if c < 0.45:
            op = self.r.choice(["+", "-", "*", "/", "//", "%", "<", "<=", ">", ">=", "==", "!=", "and", "or"])
            return f"({a} {op} {b})"
        if c < 0.55:
            return f"(not {a})" if self.r.random() < 0.5 else f"(-{a})"
        if c < 0.7:
            return f"{a}[{self.r.choice(['0', '-1', '1', '\"a\"', self.name(scope)])}]"
        if c < 0.78:
            return f"({a} if {b} else {self.expr(scope, depth + 1)})"
        if c < 0.86:
            return f"[{self.name(scope)} * 2 for {self.name(scope)} in [1, 2]]"
        if c < 0.92:
            return f"{self.name(scope)}.v"
        return f"{self.name(scope)}.get()"

    def block(self, scope, indent, depth, in_loop):
        lines = []
        for _ in range(self.r.randint(1, 4)):
            lines += self.stmt(scope, indent, depth, in_loop)
        return lines

    def stmt(self, scope, indent, depth, in_loop):
        p = " " * indent
        c = self.r.random()
        if depth > 2:
            c = c * 0.45
        if c < 0.25:
            v = self.r.choice(scope + ["n", "m"]) if scope else "n"
            if v not in scope:
                scope.append(v)
            op = self.r.choice(["=", "=", "=", "+=", "-=", "*="])
            return [f"{p}{v} {op} {self.expr(scope)}"]
        if c < 0.33:
            return [f"{p}print({self.expr(scope)})"]
        if c < 0.38:
            t = self.name(scope)
            return [f"{p}{t}[{self.r.choice(['0', '-1', '\"a\"', '\"k\"', self.name(scope)])}] = {self.expr(scope)}"]
        if c < 0.42:
            return [f"{p}{self.name(scope)}.v = {self.expr(scope)}"]
        if c < 0.45:
            a = self.name(scope)
            return [self.r.choice([f"{p}push({a}, {self.expr(scope)})", f"{p}{a}.push({self.expr(scope)})",
                                   f"{p}{a}.log.push({self.expr(scope)})", f"{p}push({a}.log, {self.name(scope)})",
                                   f"{p}{a}.push({a})"])]
        if c < 0.47:
            return [f"{p}del {self.name(scope)}[{self.r.choice(['0', '\"a\"', '-1'])}]"]
        if c < 0.49 and in_loop:
            return [f"{p}{self.r.choice(['break', 'continue'])}"]
        if c < 0.52:
            return [f"{p}return {self.expr(scope)}"]
        if c < 0.62:
            out = [f"{p}if {self.expr(scope)}:"] + self.block(scope, indent + 4, depth + 1, in_loop)
            if self.r.random() < 0.4:
                out += [f"{p}elif {self.expr(scope)}:"] + self.block(scope, indent + 4, depth + 1, in_loop)
            if self.r.random() < 0.5:
                out += [f"{p}else:"] + self.block(scope, indent + 4, depth + 1, in_loop)
            return out
        if c < 0.72:
            v = self.r.choice(["i", "j", "k"])
            if v not in scope:
                scope.append(v)
            it = self.r.choice([f"range({self.r.randint(0, 5)})", f"range(1, {self.r.randint(1, 6)}, 2)",
                                self.name(scope), '["p", "q"]', '"ab"', '{"a": 1, "b": 2}'])
            return [f"{p}for {v} in {it}:"] + self.block(scope, indent + 4, depth + 1, True)
        if c < 0.78:
            v = self.r.choice(scope + ["w"]) if scope else "w"
            if v not in scope:
                scope.append(v)
            return ([f"{p}{v} = 0", f"{p}while {v} < {self.r.randint(0, 4)}:", f"{p}    {v} += 1"]
                    + self.block(scope, indent + 4, depth + 1, True))
        if c < 0.86:
            out = [f"{p}try:"] + self.block(scope, indent + 4, depth + 1, in_loop)
            kind = self.r.random()
            if kind < 0.6:
                out += [f"{p}catch e:"] + self.block(scope + ["e"], indent + 4, depth + 1, in_loop)
            if kind > 0.4:
                out += [f"{p}finally:"] + self.block(scope, indent + 4, depth + 1, in_loop)
            return out
        if c < 0.89:
            v = self.r.choice(scope) if scope else "n"
            if v not in scope:
                scope.append(v)
            return [f"{p}make inner():", f"{p}    nonlocal {v}" if self.r.random() < 0.5 else f"{p}    pass",
                    f"{p}    {v} = {self.expr(scope, 2)}", f"{p}    return {v}", f"{p}inner()"]
        if c < 0.925:
            v = self.r.choice(["fs", "acc"])
            if v not in scope:
                scope.append(v)
            return [f"{p}{v} = []", f"{p}push({v}, lambda: {self.name(scope)})", f"{p}print({v}[0]())"]
        if c < 0.96:
            v = "o"
            if v not in scope:
                scope.append(v)
            return [f"{p}{v} = Box({self.expr(scope)})"]
        if self.r.random() < 0.8:
            a, b = self.name(scope), self.name(scope)
            return [self.r.choice([
                f"{p}{a} = {b} = {self.expr(scope)}", f"{p}if {self.expr(scope)}: {a} = {self.expr(scope)}",
                f"{p}print({self.expr(scope)} is {self.expr(scope)}, {a} is not None, sep='|')",
                f"{p}Box.total += 1", f"{p}{a}.total += {self.expr(scope)}", f"{p}print({a}.total)", f"{p}{a} ^= 2",
                f"{p}global {self.r.choice(['g', 'h', a])}\n{p}{self.r.choice(['g', 'h', a])} = {self.expr(scope)}",
                f"{p}for {self.r.choice(['g', a])} in range(2): print({a}[{self.r.randint(-3, 3)}:{self.r.randint(-3, 3)}:{self.r.choice([1, 2, -1])}])",
                f"{p}{a}.me = [{a}, {b}]", f"{p}print(min({a}, {b}), max([{a}, 1]))",
                f"{p}{a}.extend({self.expr(scope)})", f"{p}{a}.log += [{self.expr(scope)}]", f"{p}{a}.log.push({b})",
                f"{p}match {a}:\n{p}    case 1 | 2: print('m')\n{p}    case _ if {self.expr(scope)}: print('g')"])]
        return [f"{p}throw {self.expr(scope)}"]

    def program(self):
        out = ["class Box:", "    total = 0", "    log = []", "    make init(self, v):", "        self.v = v",
               "    make get(self):", "        return self.v", ""]
        for fi in range(self.r.randint(1, 4)):
            params = self.r.sample(["a", "b", "c"], self.r.randint(0, 3))
            fname = f"f{fi}"
            body = self.block(list(params), 4, 0, False)
            if self.r.random() < 0.7:
                body.append(f"    return {self.expr(list(params))}")
            out += [f"make {fname}({', '.join(params)}):"] + body + [""]
            self.funcs.append((fname, len(params)))
        g_scope = ["g", "h", "z"]
        out += ["g = [1, 2, 3]", 'h = {"a": 1}', "z = 5"]
        for fname, n in self.funcs:
            args = ", ".join(self.expr(g_scope, 2) for _ in range(n))
            out += ["try:", f"    print({fname}({args}))", "catch e:", '    print("E", e)']
        out += self.block(g_scope, 0, 1, False)
        return "\n".join(out) + "\n"


LEAK_RE = re.compile(r"=+\n==\d+==ERROR: LeakSanitizer.*", re.S)


def run(binary, path, args):
    try:
        r = subprocess.run([binary, *args, path], capture_output=True, text=True,
                           encoding="utf-8", errors="replace", timeout=20)
        out, err, rc = r.stdout, r.stderr, r.returncode
    except subprocess.TimeoutExpired:
        return ("", "TIMEOUT", -9), False
    leak = bool(LEAK_RE.search(err))
    err = LEAK_RE.sub("", err)
    return (out, err, "leak" if leak and rc == 1 else rc), leak


rnd = random.Random(SEED)
fails = 0
for n in range(COUNT):
    src = Gen(rnd).program()
    path = os.path.join(TMP, f"p{n}.nova")
    open(path, "w").write(src)
    # 무작위 프로그램은 끝나지 않을 수 있어서 늘 단계 한도를 둔다 (작은 값은 한도 세기 비교용)
    args = rnd.choice([["--max-steps", "200000"], ["--max-steps", "200000"], ["--max-steps", str(rnd.randint(5, 300))]])
    rv, vleak = run(VM, path, args)
    ro, oleak = run(OLD, path, args)
    bad = "Sanitizer" in rv[1] or ("runtime error:" in rv[1] and ".c:" in rv[1]) or rv[1] == "TIMEOUT"
    if rv != ro or bad or (vleak and not oleak):
        fails += 1
        keep = os.path.join(os.getcwd(), f"vm_fuzz_fail_{SEED}_{n}.nova")
        shutil.copy(path, keep)
        print(f"DIFF #{n} {args} -> {keep}\n  vm : {rv[2]} {rv[0][-200:]!r} {rv[1][-300:]!r}\n  old: {ro[2]} {ro[0][-200:]!r} {ro[1][-300:]!r}")
        if fails >= 5:
            break
print(f"\n{COUNT if fails < 5 else n + 1} programs, {fails} differences (seed {SEED})")
sys.exit(1 if fails else 0)
