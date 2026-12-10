# NOVA

**NOVA** is a clean, readable, Python-inspired scripting language designed for general software development and game engine integration, with a **C** implementation for portability and host-engine interoperability.

> **Status:** Pre-release (**v0.2.10**). Core syntax, functions (including default parameters and keyword arguments), `global` declarations, list and string data structures with Copy-on-Write (CoW) safety, `for ... in` loops, `range()`, ternary expressions, membership (`in`), host-engine interop (`nova_host`), and list, string, type/conversion, and math built-ins are implemented in C (`-std=c11`) with ASan/UBSan/LSan memory-safety checks; further language features and standard library additions are in progress.

---

## Core Goals

- Easy for beginners to learn and read
- Familiar to experienced developers without unnecessary syntax clutter
- Suitable for general software development and game engine scripting
- Independent of any single game engine or platform
- Portable and engine-friendly via a **C** implementation

---

## Language Snapshot (v0.2.10)

### Confirmed & Implemented
- **Blocks & Syntax:** Indentation-based blocks (`:`), no semicolons (`;`), no curly braces (`{}`) for blocks, and comment/whitespace handling with `INDENT`/`DEDENT` tracking
- **Variables & Scope:** Dynamic typing, assignment-based creation, mutable by default, lexical/enclosing scope lookup, `global x` / `global x, y` declarations inside functions for reading, assigning, compound-assigning (`+=`, `-=`), and CoW-mutating module-level globals, plus clear runtime errors on undefined variables
- **Operators & Expressions:**
  - Standard arithmetic (`+`, `-`, `*`, `/`, `//`, `%`), **exponentiation with `^`** (instead of `**`), comparisons, membership (`in` for element-wise equality in `list` including nested lists, and substring matching in `string`), logical `and` / `or` / `not`, and compound assignment (`+=`, `-=`)
  - Short-circuiting ternary conditional expressions (`then_expr if cond else else_expr`, including nested expressions)
- **Lists, Strings & Built-ins:**
  - List literals, nested lists, indexing (`arr[i]`), element assignment (`arr[i] = val`), numeric compound assignment (`arr[i] += val`, `arr[i] -= val`), and reference-counted Copy-on-Write (CoW) list mutation
  - Collection & slicing built-ins: `len()`, `push()`, `pop()`, `clear()`, `contains()`, `insert()`, `index()`, `remove()`, `slice()`, `range()`, `reverse()`, `count()`, `find()`, `unique()`, `sort()`, `sorted()`, `sum()`, `min()`, `max()`
  - String built-ins: `upper()`, `lower()`, `trim()`, `split()`, `replace()`, `join()`, `starts_with()`, `ends_with()`, `repeat()`, plus `reverse()`, `count()`, `find()`, `slice()`, and `len()`
  - Type, conversion & math built-ins: `type()`, `str()`, `num()`, `abs()`, `floor()`, `ceil()`, `round()`, and `xor(a, b)` with runtime error and ASan/UBSan/LSan memory checks
- **Control Flow:** `if` / `elif` / `else`, `while`, `for ... in` (over lists and strings), `break`, `continue`, `return`, and `pass` for empty blocks; **no `else` on loops**
- **Functions & Host Interop:** Declared with `make` (instead of `def`), **default parameter values** (`make fn(a, b=...)`), **keyword arguments** (`fn(b=2, a=1)` with parse/runtime validation for positional-after-keyword, duplicate keywords, unknown keywords, and missing required arguments), function calls, closures, recursion, and C host bindings (`nova_host` for userdata, native functions, globals, file/string evaluation, and invoking NOVA functions)

### TBD / Under Discussion
- **Functions & expressions:** `*args`, `**kwargs`, and `lambda`
- **Additional helpers:** Expanded standard library utilities and collection helpers
- **Keyword renames:** `except` -> `catch`, `raise` -> `throw` (and whether to keep or change others)
- **Error handling & types:** Error type details and exception semantics

---

## Repository Structure

```text
NOVA-lang/
├── README.md
├── Makefile
├── docs/
│   └── spec-v0.1.md      # Design specification
├── src/                  # C implementation (main, lexer, parser, eval, mem, nova_host)
└── examples/             # Sample NOVA scripts and error test cases