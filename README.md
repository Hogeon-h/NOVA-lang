# NOVA

**NOVA** is a clean, readable, Python-inspired scripting language designed for general software development and game engine integration, with a **C** implementation for portability and host-engine interoperability.

> **Status:** Pre-release (**v0.2.2**). Core syntax, functions, list data structures, `for ... in` loops, `range()`, membership (`in`), and list/string built-ins are implemented in C with ASan/UBSan/LSan memory-safety checks; further language features and standard library additions are in progress.

---

## Core Goals

- Easy for beginners to learn and read
- Familiar to experienced developers without unnecessary syntax clutter
- Suitable for general software development and game engine scripting
- Independent of any single game engine or platform
- Portable and engine-friendly via a **C** implementation

---

## Language Snapshot (v0.2.2)

### Confirmed & Implemented
- **Blocks & Syntax:** Indentation-based blocks (`:`), no semicolons (`;`), no curly braces (`{}`) for blocks
- **Variables:** Dynamic typing, assignment-based creation, mutable by default, lexical/enclosing scope lookup, clear runtime error on undefined variables
- **Operators & Expressions:** Standard arithmetic (`+`, `-`, `*`, `/`, `//`, `%`), **exponentiation with `^`** (instead of `**`), comparisons, membership (`in` for element-wise equality in `list` including nested lists, and substring matching in `string`), logical `and` / `or` / `not`, and compound assignment (`+=`, `-=`)
- **Lists & Built-ins:** List literals, nested lists, indexing (`arr[i]`), element assignment (`arr[i] = val`), numeric compound assignment (`arr[i] += val`, `arr[i] -= val`), and `len()`, `push()`, `pop()`, `clear()`, `contains()`, `range()` built-ins with runtime error and memory checks
- **Control Flow:** `if` / `elif` / `else`, `while`, `for ... in` (over lists and strings), `break`, `continue`, `return`, and `pass` for empty blocks; **no `else` on loops**
- **Functions:** Declared with `make` (instead of `def`), function calls, closures, and recursion

### TBD / Under Discussion
- **Functions & expressions:** Default parameters, keyword arguments, `*args`, `**kwargs`, `global`, `lambda`, and ternary expressions (`x if cond else y`)
- **Built-ins & helpers:** `xor(a, b)` helper (since `^` is used for exponentiation), and extra list/collection helpers (such as `insert()`, `index()`)
- **Keyword renames:** `except` -> `catch`, `raise` -> `throw` (and whether to keep or change others)
- **Error handling & types:** Error type details and exception semantics

---

## Repository Structure

```text
NOVA-lang/
├── README.md
├── docs/
│   └── spec-v0.1.md      # Design specification
├── src/                  # C implementation (main, lexer, parser, eval, nova_host)
└── examples/             # Sample NOVA scripts and error test cases