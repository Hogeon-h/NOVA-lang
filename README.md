# NOVA

**NOVA** is a clean, readable, Python-inspired scripting language designed for general software development and game engine integration, with a **C** implementation for portability and host-engine interoperability.

> **Status:** Pre-release (**v0.2.0**). Core syntax, functions, list data structures, membership (`in`), and list/string built-ins are implemented in C with ASan/LSan memory-safety checks; further language features and standard library additions are in progress.

---

## Core Goals

- Easy for beginners to learn and read
- Familiar to experienced developers without unnecessary syntax clutter
- Suitable for general software development and game engine scripting
- Independent of any single game engine or platform
- Portable and engine-friendly via a **C** implementation

---

## Language Snapshot (v0.2.0)

### Confirmed & Implemented
- **Blocks & Syntax:** Indentation-based blocks (`:`), no semicolons (`;`), no curly braces (`{}`) for blocks
- **Variables:** Dynamic typing, assignment-based creation, mutable by default, Python-like scope rules (Local, Enclosing, Global, Built-in), clear error on undefined variables
- **Operators & Expressions:** Standard arithmetic (`+`, `-`, `*`, `/`, `//`, `%`), **exponentiation with `^`** (instead of `**`), comparisons, membership (`in` for element-wise equality in `list` including nested lists, and substring matching in `string`), logical `and` / `or` / `not`, compound assignment, ternary expressions (`x if cond else y`)
- **Lists & Built-ins:** List literals, nested lists, indexing (`arr[i]`), element assignment (`arr[i] = val`), numeric compound assignment (`arr[i] += val`, `arr[i] -= val`), and `len()`, `push()`, `pop()`, `clear()`, `contains()` built-ins with runtime error and memory checks
- **Control Flow:** `if` / `elif` / `else`, `while`, `for ... in`, `range()`, `break`, `continue`, `pass` for empty blocks; **no `else` on loops**
- **Functions:** Declared with `make` (instead of `def`), default parameters, keyword arguments, `*args`, `**kwargs`, `global`, `lambda`, and recursion

### TBD / Under Discussion
- **Keyword renames:** `except` -> `catch`, `raise` -> `throw` (and whether to keep or change others)
- **XOR operator/function:** Proposed `xor(a, b)` helper since `^` is used for exponentiation
- **Additional list & collection helpers:** Extra methods/built-ins (such as `insert()`, `index()`) and error type details

---

## Repository Structure

```text
NOVA-lang/
├── README.md
├── docs/
│   └── spec-v0.1.md      # Design specification
├── src/                  # C implementation (main, lexer, parser, eval, nova_host)
└── examples/             # Sample NOVA scripts and error test cases