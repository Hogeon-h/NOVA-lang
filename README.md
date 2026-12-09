# NOVA

**NOVA** is a clean, readable, Python-inspired scripting language designed for general software development and game engine integration, with a planned **C** implementation for portability and host-engine interoperability.

> **Status:** Early design draft (**v0.1** — Chapters 01–07). Core syntax and function rules are taking shape; implementation and later chapters are in progress.

---

## Core Goals

- Easy for beginners to learn and read
- Familiar to experienced developers without unnecessary syntax clutter
- Suitable for general software development and game engine scripting
- Independent of any single game engine or platform
- Portable and engine-friendly via a **C** implementation

---

## Language Snapshot (v0.1: Chapters 01–07)

### Confirmed
- **Blocks & Syntax:** Indentation-based blocks (`:`), no semicolons (`;`), no curly braces (`{}`) for blocks
- **Variables:** Dynamic typing, assignment-based creation, mutable by default, Python-like scope rules (Local, Enclosing, Global, Built-in), clear error on undefined variables
- **Operators & Expressions:** Standard arithmetic (`+`, `-`, `*`, `/`, `//`, `%`), **exponentiation with `^`** (instead of `**`), comparisons, logical `and` / `or` / `not`, compound assignment, ternary expressions (`x if cond else y`)
- **Control Flow:** `if` / `elif` / `else`, `while`, `for ... in`, `range()`, `break`, `continue`, `pass` for empty blocks; **no `else` on loops**
- **Functions:** Declared with `make` (instead of `def`), default parameters, keyword arguments, `*args`, `**kwargs`, `global`, `lambda`, and recursion

### TBD / Under Discussion
- **Keyword renames:** `except` -> `catch`, `raise` -> `throw` (and whether to keep or change others)
- **XOR operator/function:** Proposed `xor(a, b)` helper since `^` is used for exponentiation
- **Operator precedence & error details:** Exact precedence table and runtime error types before implementation

---

## Planned Repository Structure

```text
nova-lang/
├── README.md
├── docs/
│   └── spec-v0.1.md      # Chapter 01–07 design specification
├── src/                  # C implementation (lexer, parser, runtime)
└── examples/             # Sample NOVA scripts