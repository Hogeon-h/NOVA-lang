# NOVA

**NOVA** is a lightweight, readable, Python-inspired scripting language designed for general-purpose programming and game engine integration.

Built with **C**, NOVA aims to combine simple syntax with a portable runtime and flexible host-engine interoperability.

> **Current Version:** v0.4.2 (Pre-release)

> **Development Status:** NOVA currently supports dynamic typing, functions (including `*args` / `**kwargs`), closures, lambdas, classes with inheritance, `try`/`catch`/`throw`, `match`, keyword arguments, global declarations, constants and enums, modules (`import`), lists, dicts, UTF-8 strings with f-strings and slices, collection and string utilities, and C host integration. Its runtime includes reference-counted memory management, Copy-on-Write (CoW) lists and dicts, and host safety limits for recursion and infinite loops. Development is ongoing, with a focus on runtime stability, memory safety, and language improvements.

---

## Core Goals

- **Readability:** Easy to learn, write, and understand.
- **Simplicity:** Familiar programming concepts without unnecessary syntax complexity.
- **Flexibility:** Suitable for general-purpose scripting and application development.
- **Embeddability:** Designed to integrate with external applications and game engines.
- **Portability:** Implemented in standard C for cross-platform compatibility.

---

## Language Features (v0.4.2)

### 1. Syntax and Variables

- Indentation-based blocks using `:`
- No semicolons or curly braces for block definitions
- Dynamic typing
- Assignment-based variable creation
- Mutable variables by default
- Lexical and enclosing scope lookup
- Runtime errors for undefined variables
- `0`, `""`, `[]`, `{}` and `None` are false in conditions (like Python)
- Comment and whitespace handling

### 2. Operators and Expressions

- Arithmetic: `+`, `-`, `*`, `/`, `//`, `%` (`%` follows Python: `-7 % 3 == 2`)
- Exponentiation: `^`
- Bitwise: `&`, `|`, `~`, `<<`, `>>` (`xor(a, b)` for exclusive or)
- Comparison operators (numbers, strings and lists: `"a" < "b"`, `[1, 2] < [1, 3]`)
- Number literals: `42`, `3.14`, `1e20`, `2.5e-3`, `0xff`
- Logical operators: `and`, `or`, `not`
- Membership operator: `in` / `not in`
  - Element matching in lists, including nested lists
  - Key matching in dicts
  - Substring matching in strings
- Compound assignment: `+=`, `-=`, `*=`, `/=`, `//=`, `%=` (also on list elements and object properties)
- Ternary conditional expressions:

```python
status = "Fast" if lap_time < 90 else "Normal"
```

Ternary expressions support short-circuit evaluation and nesting.

### 3. Data Structures

**Lists**

- List literals and nested lists
- Indexing and element assignment
- Numeric compound assignment on list elements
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

**Strings**

- `"..."`, `'...'` and multi-line `"""..."""` literals
- Length, indexing, slicing and iteration count characters, not bytes (`len("한글") == 2`)
- f-strings: `f"P{pos} {gap:+.1f}s"` with format specs `[[fill]align][+][0][width][,][.prec][f e g d % x s]`
- `format(value, spec)` does the same as `{value:spec}`

**Slices** (lists and strings): `laps[-5:]`, `xs[1:3]`, `xs[::-1]`, `xs[::2]`

**Methods** call the matching built-in: `xs.push(1)`, `xs.sort()`, `s.upper()`, `"-".join(xs)`, `d.keys()`, `(-2.5).abs()`. In-place ones (`push`, `pop`, `sort`, `remove`, `clear`, `insert`) change the original list or dict, also when it is a property or a nested item.

### 4. Built-in Functions

**Collection and List Utilities**

`len()`, `push()`, `pop()`, `clear()`, `contains()`, `insert()`, `index()`, `remove()`, `slice()`, `range()`, `reverse()`, `count()`, `find()`, `unique()`, `sort()`, `sorted()`, `sum()`, `min()`, `max()`

**String Utilities**

`upper()`, `lower()`, `trim()`, `strip(chars)`, `pad_left()`, `pad_right()`, `split()`, `replace()`, `join()`, `starts_with()`, `ends_with()`, `repeat()`, `reverse()`, `count()`, `find()`, `slice()`, `len()`. String `count` and `find` accept optional start/end character positions.

**Type Conversion and Mathematics**

`type()`, `str()`, `num()`, `abs()`, `floor()`, `ceil()`, `round(n)` / `round(n, digits)`, `xor(a, b)`, `sqrt()`, `sin()`, `cos()`, `tan()`, `asin()`, `acos()`, `atan()`, `atan2()`, `exp()`, `log(x[, base])`, `log10()`, `pow()`, `hypot()`, `clamp(x, lo, hi)`, `lerp(a, b, t)`, `sign()`, `deg()`, `rad()`, constants `pi`, `e`, `inf`

Numbers print in the shortest exact form (`1234.5678`, `0.30000000000000004`).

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
- `match value:` / `case 1 | 2:` / `case "a", "b":` / `case Tyre.SOFT:` / `case _:`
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
```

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
- Environment and closure lifetime management
- AST allocation and cleanup
- Runtime error cleanup paths

The runtime is developed and tested with AddressSanitizer (ASan), UndefinedBehaviorSanitizer (UBSan), and LeakSanitizer (LSan) where supported.

Memory safety and ownership correctness remain active development priorities.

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

Other host settings: `nova_host_set_seed(&eval, seed)` for `random()`, `nova_host_set_import_dir(&eval, dir)` to allow `import`.

Call `nova_host_set_step_limit(&eval, n)` to cap how many statements one host call may run (`0` = unlimited, the default). A script that loops forever then stops with `Step limit exceeded (possible infinite loop)`, which `try`/`catch` cannot swallow, so a bad script cannot freeze the host. The CLI accepts the same limit: `nova --max-steps 1000000 script.nova`.

The recursion guard defaults to 512 KB of C stack (half of the default 1 MB Windows thread stack). Hosts that run scripts on a bigger stack can raise it at compile time with `-DNOVA_MAX_STACK_BYTES=...`.

This architecture provides the foundation for embedding NOVA into game engines and other C-compatible applications.

---

## Development Roadmap

- Define concrete requirements for any additional general-purpose standard-library helpers before adding new APIs.
- Keep bytecode VM conversion and hot-path optimization as a separate investigation until profiling identifies an evaluator bottleneck.

---

## Changelog

### v0.4.2 (Pre-release)

**Reliability and tooling**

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
│   └── spec-v0.2.md
├── src/
│   ├── main.c        # CLI
│   ├── lexer.c       # tokens
│   ├── parser.c      # AST
│   ├── eval.c        # evaluator
│   ├── mem.c         # reference counting, values, environments
│   ├── dict.c        # dict (ordered hash table)
│   ├── nstr.c        # UTF-8, number formatting, string buffer
│   ├── stdlib.c      # standard library (math, random, map/filter, ...)
│   └── nova_host.c   # C host API
├── tests/
│   ├── regress.py    # make regress
│   └── host_api.c    # C host API typed-error test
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
```

---

## Project Status

NOVA is an actively developed, pre-release programming language.

The current focus is improving runtime reliability, strengthening memory management, expanding test coverage, and refining the language specification.

The long-term goal is to provide a readable and flexible scripting language that developers can embed into their own applications and game engines.

**NOVA is open for experimentation, testing, and development contributions.**
