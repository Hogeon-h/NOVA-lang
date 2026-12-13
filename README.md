
# NOVA

**NOVA** is a lightweight, readable, Python-inspired scripting language designed for general-purpose programming and game engine integration.

Built with **C**, NOVA aims to combine simple syntax with a portable runtime and flexible host-engine interoperability.

> **Current Version:** v0.2.11 (Pre-release)

> **Development Status:** NOVA currently supports dynamic typing, functions, closures, lambdas, classes, `try`/`catch`, keyword arguments, global declarations, lists, strings, control flow, built-in utilities, and C host integration. Its runtime includes reference-counted memory management and Copy-on-Write (CoW) list handling. Development is ongoing, with a focus on runtime stability, memory safety, and language improvements.

---

## Core Goals

- **Readability:** Easy to learn, write, and understand.
- **Simplicity:** Familiar programming concepts without unnecessary syntax complexity.
- **Flexibility:** Suitable for general-purpose scripting and application development.
- **Embeddability:** Designed to integrate with external applications and game engines.
- **Portability:** Implemented in standard C for cross-platform compatibility.

---

## Language Features (v0.2.11)

### 1. Syntax and Variables

- Indentation-based blocks using `:`
- No semicolons or curly braces for block definitions
- Dynamic typing
- Assignment-based variable creation
- Mutable variables by default
- Lexical and enclosing scope lookup
- Runtime errors for undefined variables
- Comment and whitespace handling

### 2. Operators and Expressions

- Arithmetic: `+`, `-`, `*`, `/`, `//`, `%`
- Exponentiation: `^`
- Comparison operators
- Logical operators: `and`, `or`, `not`
- Membership operator: `in`
  - Element matching in lists, including nested lists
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

**Strings**

- String literals
- String indexing and slicing
- String manipulation utilities

### 4. Built-in Functions

**Collection and List Utilities**

`len()`, `push()`, `pop()`, `clear()`, `contains()`, `insert()`, `index()`, `remove()`, `slice()`, `range()`, `reverse()`, `count()`, `find()`, `unique()`, `sort()`, `sorted()`, `sum()`, `min()`, `max()`

**String Utilities**

`upper()`, `lower()`, `trim()`, `split()`, `replace()`, `join()`, `starts_with()`, `ends_with()`, `repeat()`, `reverse()`, `count()`, `find()`, `slice()`, `len()`

**Type Conversion and Mathematics**

`type()`, `str()`, `num()`, `abs()`, `floor()`, `ceil()`, `round(n)` / `round(n, digits)`, `xor(a, b)`

### 5. Control Flow

- `if`, `elif`, `else`
- `while` loops
- `for ... in` loops over lists and strings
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

**Error Handling**

```python
try:
    value = data[10]
catch err:
    print("failed:", err)
```

- `catch` may omit the variable name
- The variable holds the error message as a string
- Errors raised inside `try` are not printed to stderr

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

Call `nova_host_set_step_limit(&eval, n)` to cap how many statements one host call may run (`0` = unlimited, the default). A script that loops forever then stops with `Step limit exceeded (possible infinite loop)`, which `try`/`catch` cannot swallow, so a bad script cannot freeze the host. The CLI accepts the same limit: `nova --max-steps 1000000 script.nova`.

The recursion guard defaults to 512 KB of C stack (half of the default 1 MB Windows thread stack). Hosts that run scripts on a bigger stack can raise it at compile time with `-DNOVA_MAX_STACK_BYTES=...`.

This architecture provides the foundation for embedding NOVA into game engines and other C-compatible applications.

---

## Development Roadmap

The following features are under consideration or planned for future development.

### Functions and Expressions

- Variadic arguments (`*args`)
- Keyword variadic arguments (`**kwargs`)

### Standard Library

- Additional collection utilities
- Expanded string manipulation functions
- More general-purpose built-in utilities

### Error Handling

- Raising errors from scripts (`throw`)
- Error type definitions

Language design decisions may change as development progresses.

---

## Repository Structure

```text
NOVA-lang/
├── README.md
├── Makefile
├── docs/
│   └── spec-v0.1.md
├── src/
│   ├── main.c
│   ├── lexer.c
│   ├── parser.c
│   ├── eval.c
│   ├── mem.c
│   └── nova_host.c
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
- **Host API:** Provides communication between NOVA and external C applications.

---

## Project Status

NOVA is an actively developed, pre-release programming language.

The current focus is improving runtime reliability, strengthening memory management, expanding test coverage, and refining the language specification.

The long-term goal is to provide a readable and flexible scripting language that developers can embed into their own applications and game engines.

**NOVA is open for experimentation, testing, and development contributions.**
src/parser.c: synchronize_stmt()가 구문 경계나 줄바꿈으로 넘어가지 못하고 제자리에서 Expected expression을 반복 출력하던 무한 루프를 막았고, 블록 내부 문법 오류 뒤 따라 나오던 Unexpected dedent 같은 2차 연쇄 오류도 줄였습니다.
