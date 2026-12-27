# NOVA
 
**NOVA** is a lightweight, readable, Python-inspired scripting language designed for general-purpose programming and game engine integration.
 
Built with **C**, NOVA aims to combine simple syntax with a portable runtime and flexible host-engine interoperability.
 
> **Current Version:** v0.6.5 (Pre-release)
 
See [the v0.4.2 language specification](docs/spec-v0.4.2.md) for the implemented language syntax and runtime contracts. v0.6.0 added a bytecode VM, cached host calls, `finally`, `nonlocal`, dict comprehensions and `del`. v0.6.5 adds `is`, chained assignment, one-line blocks, `match` guards, class variables and more list and string helpers; see the changelog for details.
 
> **Development Status:** NOVA currently supports dynamic typing, functions (including `*args` / `**kwargs`), closures (with `nonlocal`), lambdas, classes with inheritance and class variables, `try`/`catch`/`finally`/`throw`, `match`, keyword arguments, global declarations, constants and enums, modules (`import`), lists, dicts (with comprehensions and `del`), UTF-8 strings with f-strings and slices, collection and string utilities, and C host integration. Functions and loops run on a bytecode VM with fallback to the tree-walking evaluator. Its runtime includes reference-counted memory management, Copy-on-Write (CoW) lists and dicts, and host safety limits for recursion and infinite loops. Development is ongoing, with a focus on runtime stability, memory safety, and language improvements.
 
---
 
## Core Goals
 
- **Readability:** Easy to learn, write, and understand.
- **Simplicity:** Familiar programming concepts without unnecessary syntax complexity.
- **Flexibility:** Suitable for general-purpose scripting and application development.
- **Embeddability:** Designed to integrate with external applications and game engines.
- **Portability:** Implemented in standard C for cross-platform compatibility.
 
---
 
## Language Features (v0.6.5)
 
### 1. Syntax and Variables
 
- Indentation-based blocks using `:`
- No semicolons or curly braces for block definitions
- A block may be one simple statement on the same line: `if x > 3: return x`, `class Empty: pass`
- Chained assignment to names: `a = b = 0`
- Dynamic typing
- Assignment-based variable creation
- Mutable variables by default
- Lexical and enclosing scope lookup
- Runtime errors for undefined variables
- `0`, `""`, `[]`, `{}` and `None` are false in conditions (like Python)
- Comment and whitespace handling
 
### 2. Operators and Expressions
 
- Arithmetic: `+`, `-`, `*`, `/`, `//`, `%` (`%` follows Python: `-7 % 3 == 2`)
- Exponentiation: `^` (`**` means the same)
- Bitwise: `&`, `|`, `~`, `<<`, `>>` (`xor(a, b)` for exclusive or)
- Comparison operators (numbers, strings and lists: `"a" < "b"`, `[1, 2] < [1, 3]`)
- Number literals: `42`, `3.14`, `1e20`, `2.5e-3`, `0xff`
- Logical operators: `and`, `or`, `not`
- Identity: `a is b`, `a is not b` (`x is None`; objects and classes compare by identity, everything else, including lists and dicts, by type and value)
- Membership operator: `in` / `not in`
  - Element matching in lists, including nested lists
  - Key matching in dicts
  - Substring matching in strings
- Compound assignment: `+=`, `-=`, `*=`, `/=`, `//=`, `%=`, `^=` / `**=` (also on list and dict items and object properties; `+=` works on numbers, strings and lists)
- Ternary conditional expressions:
 
```python
status = "Fast" if lap_time < 90 else "Normal"
```
 
Ternary expressions support short-circuit evaluation and nesting.
 
### 3. Data Structures
 
**Lists**
 
- List literals and nested lists
- Indexing and element assignment
- Compound assignment on list elements
- Reference-counted list management
- Copy-on-Write (CoW) mutation handling
 
Example:
 
```python
numbers = [10, 20, 30]
numbers.push(40)
 
numbers[0] = 100
numbers[1] += 5
 
print(numbers)
```
 
**Dicts**
 
```python
setup = {"grip": 1.2, "wing": 5}
setup["grip"] += 0.1
setup["notes"] = []
setup["notes"].push("understeer T3")
 
for key, value in setup.items():
    print(key, value)
 
print(setup.grip, "wing" in setup, setup.get("rake", 0))
```
 
- Keys: strings, numbers, `True`/`False`, `None`; insertion order is kept
- `d[k]`, `d[k] = v`, `d[k] += v`, `d.key` (read), `in`, `for k in d`, `len()`
- `keys()`, `values()`, `items()`, `get(d, k, default)`, `pop(d, k[, default])`, `remove()`, `clear()`, `merge(a, b)`
- Copy-on-write like lists, also when nested or stored on objects
- Dict comprehensions: `{c.name: c.gap for c in cars if c.gap < 1}`
- `del d[k]` removes a key; `del xs[i]` removes a list item (both copy-on-write)
 
**Strings**
 
- `"..."`, `'...'` and multi-line `"""..."""` literals
- Length, indexing, slicing and iteration count characters, not bytes (`len("한글") == 2`)
- f-strings: `f"P{pos} {gap:+.1f}s"` with format specs `[[fill]align][+][0][width][,][.prec][f e g d % x s]`
- `format(value, spec)` does the same as `{value:spec}`
 
**Slices** (lists and strings): `laps[-5:]`, `xs[1:3]`, `xs[::-1]`, `xs[::2]`
 
**Methods** call the matching built-in: `xs.push(1)`, `xs.sort()`, `s.upper()`, `"-".join(xs)`, `d.keys()`, `(-2.5).abs()`. In-place ones (`push`, `pop`, `sort`, `remove`, `clear`, `insert`, `extend`, `update`) change the original list or dict, also when it is a property or a nested item. `xs.extend(ys)` adds every item, `d.update(other)` copies keys over, and `.copy()` / `.reversed()` return new values.
 
### 4. Built-in Functions
 
**Collection and List Utilities**
 
`len()`, `push()`, `pop()`, `clear()`, `contains()`, `insert()`, `index()`, `remove()`, `slice()`, `range()`, `reverse()`, `count()`, `find()`, `unique()`, `sort()`, `sorted()`, `sum()`, `min()`, `max()`, `list(x)`, `copy(x)`, `reversed(x)`. `sorted`, `min`, `max` and `enumerate` also accept strings and dicts (keys).
 
**String Utilities**
 
`upper()`, `lower()`, `trim()`, `strip(chars)`, `pad_left()`, `pad_right()`, `split()`, `replace()`, `join()`, `starts_with()`, `ends_with()`, `repeat()`, `reverse()`, `count()`, `find()`, `slice()`, `len()`. String `count` and `find` accept optional start/end character positions. `s.split()` splits on whitespace, `s.split(",", 1)` stops after one split, and `s.split("")` gives the characters.
 
**Type Conversion and Mathematics**
 
`type()`, `str()`, `num()`, `int(x)` (drops the fraction), `bool(x)`, `ord(ch)`, `chr(n)`, `abs()`, `floor()`, `ceil()`, `round(n)` / `round(n, digits)` (negative digits round to tens, hundreds, ...), `xor(a, b)`, `sqrt()`, `sin()`, `cos()`, `tan()`, `asin()`, `acos()`, `atan()`, `atan2()`, `exp()`, `log(x[, base])`, `log10()`, `pow()`, `hypot()`, `clamp(x, lo, hi)`, `lerp(a, b, t)`, `sign()`, `deg()`, `rad()`, constants `pi`, `e`, `inf`
 
Numbers print in the shortest exact form (`1234.5678`, `0.30000000000000004`).
 
**Output**
 
`print(a, b, sep=" ", end="\n")`
 
**Sorting and Functional Helpers**
 
- `sorted(xs, key=..., reverse=True)`, `sort(xs, key=..., reverse=True)`, `min/max(xs, key=...)`, `min(a, b, c)`, `max(a, b, c)`
- `map(f, xs)`, `filter(f, xs)`, `any(xs)`, `all(xs)`, `flatten(xs)`, `chunk(xs, size)`, multi-input `zip(...)`, `set_union(...)`, `set_intersection(...)`, `set_difference(...)`, `enumerate(xs[, start])`
- List comprehensions: `[c.name for c in cars if c.pit_stops == 0]`
 
**Random** (deterministic per evaluator, so replays and multiplayer match)
 
`random()`, `randint(a, b)`, `uniform(a, b)`, `choice(xs)`, `shuffled(xs)`, `seed(n)`; hosts call `nova_host_set_seed(&eval, race_seed)`
 
### 5. Control Flow
 
- `if`, `elif`, `else`
- `while` loops
- `for ... in` loops over lists, dicts (keys) and strings (characters)
- Unpacking: `for i, x in enumerate(xs)`, `for k, v in d.items()`, `a, b = b, a`, `lo, hi = min_max(xs)` with `return lo, hi`
- `match value:` / `case 1 | 2:` / `case "a", "b":` / `case Tyre.SOFT:` / `case _:`, with optional guards: `case _ if speed > 300:`
- Numeric loops: `for i in range(n)`, `for i in range(a, b, step)`, `for i in 1 to 10` (inclusive). `for ... in range(...)` counts without building a list, so huge ranges use no memory; `range()` used as a value is limited to 10 million items
- `break`
- `continue`
- `return`
- `pass`
 
NOVA currently does not support loop-level `else` clauses.
 
### 6. Functions and Scope
 
Functions are declared using `make` instead of Python's `def`.
 
Supported features include:
 
- Function declarations and calls
- Variadic positional (`*args`) and keyword (`**kwargs`) parameters, plus `*iterable` / `**dict` call expansion
- Multiple parameters
- Default parameter values
- Keyword arguments
- Closures
- Recursive function calls (deep recursion stops with a catchable `Maximum recursion depth exceeded` error instead of crashing the host)
- Lambda expressions: `double = lambda x: x * 2`, `lambda x, y=2: x * y`
- Global variable declarations using `global`
- `nonlocal x` lets an inner function reassign a variable of the enclosing function (`No binding for nonlocal 'x' found` if there is none)
 
```python
make counter():
    n = 0
    make inc(k=1):
        nonlocal n
        n += k
        return n
    return inc
```
 
Example:
 
```python
make calculate(speed, laps=3):
    return speed * laps
 
result = calculate(speed=120, laps=5)
print(result)
```
 
**Global Variables**
 
Functions can explicitly declare access to module-level variables using `global`.
 
```python
score = 0
 
make add_score(points):
    global score
    score += points
 
add_score(100)
print(score)
```
 
Changing a list in place (`push`, `pop`, `insert`, `remove`, `clear`, `sort`, `items[i] = v`) updates the original list even from inside a function, including nested lists (`grid[r][c] = 1`) and lists stored on objects (`push(self.laps, t)`). `global` is only needed when a function *re-assigns* a module-level name.
 
**Classes**
 
```python
class Car:
    make init(self, name, speed):
        self.name = name
        self.speed = speed
 
    make boost(self, amount):
        self.speed += amount
        return self.speed
 
car = Car("ORN", 300)
print(car.boost(10))
```
 
- `init` is called when an instance is created
- Methods receive the instance as their first parameter (`self`)
- Instances are shared by reference (`b = a` points to the same object)
 
**Class variables**
 
```python
class Car:
    count = 0
    wheels = 4
    make init(self, name):
        self.name = name
        Car.count += 1
 
class Truck(Car):
    wheels = 6
 
a = Car("a")
t = Truck("t")
print(Car.count, a.wheels, t.wheels)   # 2 4 6
```
 
- Shared by the class and inherited; read them as `Car.count` or `self.count`, change them with `Car.count = ...`
- `self.count = ...` creates a property on that object only
- Different from Python: `self.parts.push(x)` on a class-variable list gives that object its own copy. Use `Car.parts.push(x)` to change the shared list
 
**Inheritance**
 
```python
class F1Car(Car):
    make init(self, name, drs):
        super().init(name)
        self.drs = drs
 
print(isinstance(F1Car("ORN", True), Car))
```
 
- Methods and `init` are found through the base classes; `super().method(...)` calls the parent's version
- `Car.method(obj, ...)` calls a method directly
 
**Constants and Enums**
 
```python
const MAX_LAPS = 70
 
enum Tyre:
    SOFT
    MEDIUM
    HARD = 10
 
print(Tyre.SOFT, Tyre.HARD, keys(Tyre))   # 0 10 ["SOFT", "MEDIUM", "HARD"]
```
 
Changing a constant is an error. An enum is a constant dict, so `Tyre.SOFT`, `Tyre["SOFT"]` and `for name in Tyre` work.
 
**Modules**
 
`import "helpers.nova"` runs another file once and makes its functions and values available. Files are only read from the folder the host allows (`nova_host_set_import_dir`, off by default; the CLI uses the script's folder), and absolute paths or `..` are rejected.
 
**Error Handling**
 
```python
try:
    value = data[10]
catch err:
    print("failed:", err)
finally:
    print("always runs")
```
 
- `finally` always runs, after `try` or `catch`, also when they `return`, `break` or `continue`; `try:` … `finally:` without `catch` is allowed and lets the error continue after the cleanup
- A `return`, `break`, `continue` or error inside `finally` replaces the earlier result (as in Python)
 
- `throw value` raises an error whose message is the value as text
- `assert condition, "message"`
- `catch` may omit the variable name
- The variable holds the error message as a string
- Errors raised inside `try` are not printed to stderr
- `error_type()` and `error_code()` expose the last caught error classification without changing the message-string behavior
 
Keyword argument handling includes validation for duplicate arguments, unknown keywords, missing required arguments, and positional arguments supplied after keyword arguments.
 
### 7. Memory Management
 
NOVA includes a runtime memory management system implemented in C.
 
Current memory management features include:
 
- Reference counting for managed values
- Copy-on-Write (CoW) list mutation
- Value cloning and release operations
- Environment and closure lifetime management (closures that a function stores in its own lists, dicts or objects are freed when the call ends; this includes objects of classes defined inside the function)
- Cycle collection for objects, classes and closures that refer to each other
- AST allocation and cleanup
- Runtime error cleanup paths
 
The runtime is developed and tested with AddressSanitizer (ASan), UndefinedBehaviorSanitizer (UBSan), and LeakSanitizer (LSan) where supported.
 
Memory safety and ownership correctness remain active development priorities.
 
**Cycle collection.** Reference counting frees most values immediately. Objects that point at each other (`a.other = b` and `b.other = a`) are found by a cycle collector, which runs automatically when the number of live objects, classes and closure scopes reaches 10,000 and then each time it doubles, and once more when an evaluator is freed. A game can control when it runs:
 
```c
nova_host_collect_garbage(&eval);        /* run now, for example on a loading screen; returns how many it freed */
nova_host_set_gc_threshold(&eval, 0);    /* turn automatic collection off, or pass another starting count */
```
 
Values the host still holds are never collected. If a host keeps a value from a cycle after freeing its evaluator, that cycle is no longer tracked and the host has to break it.
 
Very long chains and deeply nested lists are released and compared with loops, so they do not overflow the C stack.
 
### 8. C Host Integration
 
NOVA provides a C host API through `nova_host`.
 
The API is designed to allow external applications and engines to communicate with the NOVA runtime.
 
Current integration capabilities include:
 
- Registering native C functions
- Passing user-defined data through `userdata`
- Setting and retrieving script globals
- Evaluating NOVA source strings
- Executing NOVA source files
- Calling NOVA functions from C
 
Each host call (`nova_host_eval_string`, `nova_host_eval_file`, `nova_host_call_func`) starts with a clean error state, so a script error in one frame does not block later calls. The last error message stays available in `eval->last_error_msg`.
 
Native functions can raise classified errors with `nova_raise_typed(eval, "NetworkError", code, message)`. The host can inspect `eval->last_error_type` and `eval->last_error_code`; scripts can query the last error with `error_type()` and `error_code()`.
 
**Calling the same function every frame.** Look the function up once and keep a handle:
 
```c
NovaHostFunc* on_update = nova_host_get_func(&eval, "on_update"); /* NULL if missing */
double args[2] = {dt, lap}, result = 0;
nova_host_call_numbers(&eval, on_update, 2, args, &result);        /* numbers in, number out */
nova_host_call_cached(&eval, on_update, argc, argv, &out);         /* any NovaValue arguments */
nova_host_func_free(on_update);
```
 
The handle remembers the name, so it keeps working after the script is reloaded or the function is redefined. It skips the name lookup and, for compiled functions, the general argument-binding path (about 1.5x faster per call than `nova_host_call_func`). Errors and the step limit behave exactly as with `nova_host_call_func`.
 
Other host settings: `nova_host_set_seed(&eval, seed)` for `random()`, `nova_host_set_import_dir(&eval, dir)` to allow `import`.
 
Call `nova_host_set_step_limit(&eval, n)` to cap how many statements one host call may run (`0` = unlimited, the default). A script that loops forever then stops with `Step limit exceeded (possible infinite loop)`, which `try`/`catch` cannot swallow, so a bad script cannot freeze the host. The CLI accepts the same limit: `nova --max-steps 1000000 script.nova`.
 
The step limit counts statements, not work done inside built-in functions, so one statement such as `sorted(huge_list)` still runs to completion. Keep a time budget on the host side as well if scripts are untrusted.
 
**Threads.** One parsed program (`NovaProgram`) may be run by several evaluators on different threads at the same time; the shared syntax tree uses atomic reference counts and its lookup caches are safe to share. Everything else belongs to one thread at a time: an evaluator, the values it returns, and native functions' `userdata`. Do not pass a `NovaValue` or call into one `NovaEvaluator` from two threads at once. `make thread-test` checks the shared-program case under ThreadSanitizer.
 
**Recursion depth.** A script stops with a catchable `Maximum recursion depth exceeded` at 1000 nested calls, or earlier if it uses too much C stack. The stack limit defaults to 512 KB (half of the default 1 MB Windows thread stack), which allows about 400 nested calls in an optimised build, or about 100 when each call goes through a built-in such as `max([f(n - 1), 0])`. A host that runs scripts on a bigger stack can raise it once at startup:
 
```c
nova_host_set_max_stack(4 * 1024 * 1024); /* keep it well below the thread's real stack size */
```
 
The setting applies to the whole process. `-DNOVA_MAX_STACK_BYTES=...` changes the default at compile time. The command-line `nova` uses half of the system stack limit on Linux and macOS, and runs the script on an 8 MB stack thread on Windows, so optimised builds reach the 1000-call limit. Unoptimised builds use more stack per call.
 
This architecture provides the foundation for embedding NOVA into game engines and other C-compatible applications.
 
---
 
## Performance Benchmarks
 
Run `make benchmark` to compare NOVA with Python, Lua 5.4, and Wren on loops, function calls, global lookup width, closure lookup depth, list access, dictionary access, and string splitting. Workloads use matching iteration counts and explicit-loop collection setup, and each runtime must produce the same expected result. The runner performs three warmups and reports the median of 15 timed processes by default. It alternates runtime order between samples. NOVA is built with `-O2`; timings include process startup and source parsing. The `NOVA/Python` ratio is NOVA time divided by Python time, so values above `1` mean NOVA took longer.
 
On Linux, separate runs sample each process's `VmHWM` from `/proc` and report median peak resident set size (RSS). This is process memory, not cumulative allocation volume. Only a Lua 5.4 executable named `lua5.4` is auto-detected; a different version is not a valid substitute. Lua 5.4 and Wren are optional; missing interpreters are reported and skipped. Use `--runs N`, `--warmups N`, or `--no-memory` to adjust the run.
 
Sample local baseline (not a cross-machine performance claim):
 
| Workload | NOVA | Python | NOVA/Python | NOVA CV | Python CV |
|---|---:|---:|---:|---:|---:|
| Loops | 0.053 s | 0.046 s | 1.15x | 6.24% | 21.40% |
| Function calls | 0.062 s | 0.033 s | 1.90x | 20.13% | 26.06% |
| Global lookup width | 0.023 s | 0.024 s | 0.98x | 13.34% | 15.91% |
| Closure lookup depth | 0.018 s | 0.019 s | 0.92x | 28.01% | 21.76% |
| List access | 0.044 s | 0.037 s | 1.20x | 10.82% | 20.82% |
| Dictionary access | 0.047 s | 0.045 s | 1.05x | 16.21% | 21.35% |
| String split | 0.008 s | 0.019 s | 0.46x | 21.39% | 10.73% |
 
| Workload | NOVA peak RSS | Python peak RSS |
|---|---:|---:|
| Loops | 2.05 MiB | 9.86 MiB |
| Function calls | 2.11 MiB | 9.88 MiB |
| Global lookup width | 2.08 MiB | 9.94 MiB |
| Closure lookup depth | 2.09 MiB | 9.92 MiB |
| List access | 2.11 MiB | 9.85 MiB |
| Dictionary access | 2.12 MiB | 9.86 MiB |
| String split | 2.11 MiB | 9.83 MiB |
 
Environment: Linux x86_64 container (2 vCPU, AMD EPYC 7763), GCC 13.3.0, Python 3.14.2; 15-run medians after 3 warmups. The CV is sample standard deviation divided by mean; the observed 6.24-28.01% spread is high, so treat these as noisy diagnostics, not optimization proof. A separate 50-run check also showed high variance. Lua 5.4 and Wren were not installed, so they are not represented in this baseline.
 
### Evaluator Profiling and Optimizations
 
GCC `gprof` profiles were collected from optimized (`-O2 -pg`) builds using a two-million-iteration loop and a one-million-call function workload. In the initial loop profile, `env_find_local` accounted for 53.0% of sampled time across about 8 million calls. Caching binding-name lengths reduced its sampled share to 34.6%; the lookup count remained the same, so the scan itself is still a candidate for future work.
 
The function profile showed `nova_env_try_break_cycle` at 15.3% across about 2 million calls. Calls releasing an evaluator-owned global environment were repeatedly scanning its bindings even though `nova_evaluator_free()` explicitly clears that environment. Root environments are now marked and skip this scan; local closure environments retain cycle detection.
 
Environment lookup now uses a hybrid index: scopes with fewer than eight bindings keep linear lookup, while larger scopes use a per-environment open-addressed name index. Binding lengths are cached in both paths. If index allocation fails, the index is discarded and lookup safely falls back to the linear path. The index is updated for script and C Host API bindings and freed with its environment.
 
These profile percentages are directional: `gprof` samples at 10 ms resolution and instrumentation changes runtime cost. The shared development container also showed high benchmark CV, so the cross-language table above is not proof of optimization speedup.
 
### Bytecode VM
 
`make` functions and loops are compiled to bytecode the first time they run (`src/vm.h`); everything else still runs on the tree-walking evaluator, and the two mix freely:
 
- **Fixed local slots.** A function's parameters and assigned locals get slot numbers at compile time and are read and written by index. The slots live in the normal call environment but stay invisible to name lookup until first assigned, so reading a name before assigning it still reads the outer variable, closures still capture the environment, and fallback code sees the same variables.
- **Fused instructions.** Arithmetic and comparisons read locals and constants directly (`total = total + i`, `while i < n`), loops jump back with the condition check at the bottom, and `for x in range(...)` / `for x in list` run without building lists.
- **Direct calls.** Calls between compiled functions, method calls on objects and class construction bind arguments straight into the callee's frame. Call frames are recycled.
- **Copy-free indexing.** `d["key"]`, `xs[i]`, `d["key"] = v` and `xs[i] = v` on local variables use the constant key without copying it and keep copy-on-write semantics.
- **Fallback.** Any statement or expression the compiler does not handle natively (try, match, list comprehensions, f-strings, less common built-in calls, ...) is run by the tree-walking evaluator in the same environment. Functions that declare a `const` are not compiled. Names declared `global` or `nonlocal` are read and written by name instead of by slot.
- **Loops outside functions** (top-level code, class bodies) are compiled too, using name lookups instead of slots.
 
Statement counting for the step limit, line numbers and every error message are unchanged. `make vm-diff` runs all regression programs, each of them wrapped in a function, and VM-specific cases through a VM build and a `-DNOVA_NO_VM` build and checks that stdout, stderr, exit codes and step-limit stops are identical (1782 runs). `make vm-fuzz` does the same with random programs (functions, loops, `try`/`finally`, closures, `nonlocal`, objects, class variables, indexing, `del`); several thousand were compared during development with no differences. `make gc-stress` repeats that with a build that runs the cycle collector on every allocation. `make depth-test` checks that recursion reaches the call limit. GCC and Clang use threaded dispatch (computed goto); other compilers, including MSVC, use a `switch` (`-DNOVA_VM_SWITCH` forces it). Compiled bytecode is attached to the shared syntax tree with an atomic compare-and-swap, so one program can still run on several threads.
 
Local measurements (larger workloads, best of 3, startup included; Python 3.13 for reference):
 
| Workload | Before | After | Speedup | Python |
|---|---:|---:|---:|---:|
| Recursive `fib(27)` | 0.114 s | 0.056 s | 2.0x | 0.030 s |
| `while` loop, 3M iterations in a function | 0.530 s | 0.128 s | 4.1x | 0.124 s |
| `for range` loop, 3M iterations at top level | 0.227 s | 0.161 s | 1.4x | 0.156 s |
| Objects (constructor + method + properties) | 0.204 s | 0.091 s | 2.2x | 0.041 s |
| Dict reads and writes with string keys | 0.191 s | 0.087 s | 2.2x | 0.040 s |
| List build, iterate, index assignment | 0.071 s | 0.035 s | 2.0x | 0.029 s |
| Closure calls | 0.078 s | 0.047 s | 1.7x | 0.035 s |
 
Deep recursion and object-heavy code are still about 2x behind CPython; the remaining cost is call-frame setup.
 
---
 
## Development Roadmap
 
- Define concrete requirements for any additional general-purpose standard-library helpers before adding new APIs.
- Reduce call-frame setup cost (recursion and method calls are about 2x behind CPython).
- Compile more expression kinds natively (built-in calls such as `len`/`str`/`push`, f-strings, list comprehensions) instead of falling back to the tree-walking evaluator.
 
---
 
## Changelog
 
### v0.6.5 (Pre-release) — More syntax, class variables, cycle collector
 
Also contains the parts of v0.6.0 that were merged after the v0.6.0 tag was created (`finally`, `nonlocal`, dict comprehensions, `del`, the closure leak fix).
 
**New syntax**
 
- `is` / `is not`
- Chained assignment `a = b = 0`
- `**` as an alias of `^`, and `^=` / `**=`
- One-line blocks: `if x: return 1`, `class Empty: pass`
- `match` guards: `case _ if v > 100:`
- Class variables, inherited by subclasses
 
**New functions and methods**
 
- `list`, `reversed`, `copy`, `int`, `bool`, `ord`, `chr`
- `.extend()`, `.update()`, `.copy()`, `.reversed()`
- `sorted`, `min`, `max` and `enumerate` on strings and dicts
- `split()` on whitespace, with a limit, and into characters
 
**Fixed**
 
- `print(..., sep=, end=)` printed the named values instead of using them
- `round(x, -2)` rounds to hundreds
- `split("")` cut Korean and other non-ASCII characters into bytes
- `obj.x += [1]`, `d["k"] += [2]` and `xs[0] += "b"` raised an error
- `+` on unsupported values names both types in the error
- Objects of a class defined inside a function leaked when the call ended
- Recursion stopped at about 225 nested calls (75 through built-ins) because each call used too much C stack. The command line now reaches the 1000-call limit, also through methods, built-ins and `try`; on Windows it runs the script on an 8 MB stack thread
 
**Stability**
 
- Cycle collector: objects, classes and closures that point at each other are freed, and reloading a script no longer leaks them. In a test with cars that reference each other, peak memory went from 258 MB to 13 MB
- Releasing a chain of 300,000 linked objects, or comparing very deeply nested lists, crashed the process with a C stack overflow
- Fixed three bad paths when memory runs out while parsing or compiling
 
**Performance**
 
- `s[i]` and slices on long Korean and other non-ASCII strings: about 6x faster in a 15,000-character loop
- `len`, `min`, `max`, `abs`, `floor`, `ceil`, `round`, `str`, `type` and `push` run as VM instructions: a loop of built-ins and `push` takes 71% less time
- Functions that use `global` or `nonlocal` run on the bytecode VM: 42% less time
- Function calls: 25% less time in a recursive benchmark
- An object and its properties are one allocation, and objects of a class share their property names: linked objects take 34% less time
- Times are compared with v0.6.0 (median of 15 runs). Loops, dicts, closures and sorting are about the same
 
**C host compatibility**
 
- New: `nova_host_set_max_stack(bytes)`, `nova_host_collect_garbage(eval)`, `nova_host_set_gc_threshold(eval, objects)`
- `NovaEvaluator` and `NovaValue` are unchanged. `NovaEnv`, `NovaList`, `NovaDict`, `NovaClass`, `NovaInstance`, `NovaExpr`, `NovaStmt` and token numbers changed: rebuild hosts that use those structs directly
- 230 regression cases, 1782 VM comparisons
 
### v0.6.0 (Pre-release) — Bytecode VM, new syntax, stability
 
**New syntax**
 
- `try` / `catch` / `finally`, and `try` / `finally` without `catch`
- `nonlocal` declarations
- Dict comprehensions `{k: v for ... in ... if ...}`
- `del xs[i]` and `del d[k]`
- `finally` is a new keyword; `nonlocal` and `del` are only special at the start of a statement, so existing variables or functions with those names keep working
 
**Stability**
 
- Closures stored in a function's own lists, dicts or objects (for example `push(handlers, lambda: ...)`) no longer leak their environment after the call
- `-x` no longer replaces an error raised while evaluating `x` with `Unary '-' requires a number`
- `make vm-fuzz`: random-program comparison of the VM and the tree-walking evaluator under ASan/UBSan/LSan, also run by `make test`
 
**Bytecode VM** (see *Bytecode VM* above)
 
- Functions and loops are compiled to bytecode on first run, with fixed local slots, fused arithmetic/compare instructions, direct calls between compiled functions, direct method calls and constructors, and copy-free local indexing; unsupported code falls back to the tree-walking evaluator in the same environment
- 1.4x to 4x faster on loops, recursion, objects, dicts and lists; identical output, errors and step counting (`make vm-diff`, also run by `make test`)
- Fixed: `for i in range(...)` inside functions built the whole list when the parser stored an empty argument-expansion array; it now counts lazily like at the top level
- New host API: `nova_host_get_func`, `nova_host_call_cached`, `nova_host_call_numbers`, `nova_host_func_free` (call a function by handle every frame)
- `make` now builds `./nova` with `-O2` (it was unoptimised)
- `NovaEvaluator` and `NovaValue` are unchanged, so Rust/C hosts that mirror them do not need changes. `NovaEnv` (nonlocal names), `NovaStmt` (`vm_chunk` fields, `finally` block) and token numbers (`TOK_FINALLY`) changed: rebuild hosts that use those structs directly
 
**Earlier unreleased work included in v0.6.0**
 
**Safety (found with libFuzzer, ASan, UBSan and TSan)**
 
- A stray block keyword such as `catch:` at the top level no longer makes the parser loop forever
- Fixed a double free when a chained comparison like `1 < 2 <` fails to parse
- Very deeply nested expressions now stop with `Expression is nested too deeply` instead of overflowing the C stack (limit 200 levels, `-DNOVA_MAX_EXPR_DEPTH=...`); an `if` takes at most 1000 `elif` branches, and `elif` chains are parsed, run and freed without recursion so they fit small stacks such as unoptimised MSVC builds
- Huge numbers no longer cause undefined behaviour when converted to integers: bitwise operators raise `Bitwise operand is too large`, and ranges, indexes, slices, string repetition, `%x` formatting and `seed()` clamp safely; huge format widths raise `Bad format spec`
- One parsed `NovaProgram` can now be run by evaluators on several threads at once (atomic AST reference counts); `make thread-test` runs this under ThreadSanitizer
- 17 new regression cases (168 total) under ASan/UBSan/LSan
 
**Performance**
 
- Object property reads and writes remember where they found the property last time and skip `strlen`
- Method calls on objects no longer create and release a temporary function value
- Rarely used expression kinds moved out of the main evaluator loop so the hot paths stay small
- Object-heavy benchmark about 13% faster; loops, recursion, strings and tables unchanged (within measurement noise)
 
**C host compatibility**
 
- No changes to `eval.h` or `nova_host.h` functions; `NovaParser` gained one field, so rebuild hosts that embed the parser struct
 
### v0.5.0 (Pre-release) — Runtime Stability
 
**Reliability and memory validation**
 
- Moved `global` declaration tracking into each environment so freeing one evaluator cannot erase another evaluator's runtime state
- Added host API checks for recovery after an uncaught error and evaluator independence during a reentrant native callback
- Expanded sanitizer-backed regressions to cover repeated CoW allocation, mutual closure cycles, nested escaped closures, and exception-path cleanup
- Cached environment binding name lengths to avoid repeated `strlen` work during local lookup
- Skipped closure-cycle scans for evaluator-owned globals, which are explicitly cleared during evaluator teardown
- Added a per-environment name index for scopes with at least eight bindings, retaining linear lookup for smaller scopes and a safe linear fallback if index allocation fails
- The regression suite now passes 151 cases under ASan/UBSan/LSan; this is evidence for tested paths, not a guarantee that all memory issues are eliminated
 
**Documentation and benchmarks**
 
- Added the v0.4.2 implementation-grounded language specification covering syntax, errors, modules, and the C host API
- Added `make benchmark` with matched collection setup, Lua 5.4 validation, result checks, timing ratios and CV, and Linux peak-RSS sampling
- No language features were added in this release
 
**C host compatibility**
 
- `NovaEnv` layout changed; rebuild hosts or bindings that mirror public NOVA structs
 
### v0.4.2 (Pre-release)
 
**Reliability and tooling**
 
- Added an implementation-grounded v0.4.2 language specification covering syntax, runtime behavior, errors, modules, and the C host API
- Added a C host API integration test for typed error propagation, recovery on subsequent host calls, and preservation of the last error metadata
- Run the host API test under ASan/UBSan/LSan with `make test`, and added a Windows MSVC build/run step to CI
- Verified the host API test with Valgrind; no definite or indirect leaks detected
 
### v0.4.1 (Pre-release)
 
**Fixes**
 
- Made the recursion-limit recovery regression portable to Windows' smaller default stack budget; runtime behavior is unchanged
- Added a C host API regression test for custom error type/code propagation, run by `make test` and Windows CI
 
### v0.4.0 (Pre-release)
 
**New**
 
- Added named `*args` / `**kwargs` parameters and `*iterable` / `**dict` call expansion
- Added `flatten`, `chunk`, multi-input `zip`, and ordered list-based `set_union`, `set_intersection`, and `set_difference`
- Added `strip(chars)`, `pad_left`, `pad_right`, and start/end character bounds for string `count` / `find`
- Added catchable error classifications: `error_type()`, `error_code()`, and the C host API `nova_raise_typed()`
 
**Reliability and tooling**
 
- Improved parser recovery to reduce cascading diagnostics and misleading dedent errors
- Added GitHub Actions coverage for Linux sanitizers and a Windows MSVC build/regression run
- Expanded the regression suite to 146 cases; local GCC/Clang builds, ASan/UBSan/LSan, and a focused Valgrind leak check pass
 
**Compatibility note**
 
- `NovaEvaluator` gained error-classification fields. Rebuild C hosts and update bindings that mirror its struct layout.
 
### v0.3.0
 
**Fixes**
 
- Strings: `len`, indexing, slicing, `for`, `find` and `reverse` count characters, not bytes (`len("한글") == 2`)
- Numbers print in the shortest exact form (`str(1234.5678)` was `"1234.57"`)
- `%` follows Python (`-7 % 3 == 2`)
- Number literals `1e20`, `2.5e-3`, `0xff`
- `[]` and `{}` are false in conditions
- Errors inside `try` (undefined variable, missing or unexpected argument) were printed and `catch e` got an old message
- `pass` and docstrings allowed in a class body
- `for i in range(huge)` no longer builds a list first (it could run out of memory); `range()` as a value is limited to 10 million items
- `S_ISDIR` is defined when missing, so `nova_host.c` compiles with MSVC
 
**New**
 
- Dicts, f-strings and `format()`, `'...'` and `"""..."""` strings, slices
- Method syntax: `xs.push(1)`, `s.upper()`, `d.keys()`
- Math functions, seeded random (`nova_host_set_seed`), `sorted`/`sort`/`min`/`max` with `key=` and `reverse=`, `map`, `filter`, `any`, `all`, `zip`, `enumerate`
- List comprehensions, unpacking (`for i, x in ...`, `a, b = b, a`, `return a, b`)
- `match`/`case`, `throw`, `assert`
- Class inheritance with `super()`, `Class.method(obj)`, `isinstance`
- `const`, `enum`, `import "file.nova"` (`nova_host_set_import_dir`)
- Bitwise operators, comparing strings and lists
- Line breaks inside `()`, `[]` and `{}`
- Step limit against infinite loops (`nova_host_set_step_limit`, CLI `--max-steps`)
- `nova_raise()` for catchable errors from native functions
- Regression suite: `make regress` (130 cases under ASan/UBSan/LSan)
 
**Changed behavior**
 
- `[]` and `{}` are false, `-7 % 3` is `2`, numbers print with more digits (`10 / 3` → `3.3333333333333335`)
- `pi`, `e`, `inf` and standard library names (`keys`, `map`, `random`, ...) are predefined; a script can still define its own with the same name
- `NovaEvaluator` has new fields; hosts that mirror the struct (for example from Rust) must update it
 
### v0.2.11
 
- `src/parser.c`: `synchronize_stmt()` no longer loops forever printing `Expected expression` when it cannot move past a statement boundary or line break; follow-up errors such as `Unexpected dedent` after a syntax error inside a block are reduced
- The build compiles again, `lambda` no longer crashes, `False` is recognized, changes to nested lists and lists on objects are kept, deep recursion stops with an error instead of crashing, and a host error no longer blocks later calls
 
---
 
## Repository Structure
 
```text
NOVA-lang/
├── README.md
├── Makefile
├── docs/
│   ├── spec-v0.1.md
│   ├── spec-v0.2.md
│   └── spec-v0.4.2.md
├── src/
│   ├── main.c        # CLI
│   ├── lexer.c       # tokens
│   ├── parser.c      # AST
│   ├── eval.c        # evaluator
│   ├── vm.h          # bytecode compiler + VM (included by eval.c)
│   ├── mem.c         # reference counting, values, environments
│   ├── dict.c        # dict (ordered hash table)
│   ├── nstr.c        # UTF-8, number formatting, string buffer
│   ├── stdlib.c      # standard library (math, random, map/filter, ...)
│   └── nova_host.c   # C host API
├── tests/
│   ├── regress.py    # make regress
│   ├── vm_diff.py    # make vm-diff (VM build vs tree-walker build)
│   ├── vm_fuzz.py    # make vm-fuzz (random programs, VM vs tree-walker)
│   ├── host_api.c    # C host API typed-error test
│   └── thread_shared_program.c # make thread-test (one program, many threads)
└── examples/
    └── Sample NOVA scripts and test cases
```
 
---
 
## Implementation
 
NOVA is implemented in **C11** (`-std=c11`).
 
Its runtime is organized around several core components:
 
- **Lexer:** Tokenizes NOVA source code.
- **Parser:** Converts tokens into an Abstract Syntax Tree (AST).
- **AST:** Represents program structure and expressions.
- **Evaluator:** Executes parsed NOVA programs.
- **Memory Manager:** Handles value ownership, reference counting, and memory cleanup.
- **Standard Library:** Native functions registered at startup (math, random, dict and list helpers).
- **Host API:** Provides communication between NOVA and external C applications.
 
Build and test:
 
```text
make            # ./nova
make asan       # ./nova_asan (ASan/UBSan/LSan)
make test       # sanitizer checks
make host-test  # typed C host API test
make regress    # regression suite
make spec-test  # execute NOVA examples embedded in the language specification
make vm-diff    # compare the bytecode VM with the tree-walking evaluator
make vm-fuzz    # same with random programs (FUZZ_N=150 FUZZ_SEED=1)
make benchmark  # local NOVA/Python/Lua 5.4/Wren benchmarks (available runtimes)
```
 
---
 
## Project Status
 
NOVA is an actively developed, pre-release programming language.
 
The current focus is improving runtime reliability, strengthening memory management, expanding test coverage, and refining the language specification.
 
The long-term goal is to provide a readable and flexible scripting language that developers can embed into their own applications and game engines.
 
**NOVA is open for experimentation, testing, and development contributions.**
