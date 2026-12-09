# NOVA Language Specification (v0.1 — Chapters 01–07)

> **Status:** Draft specification. **Confirmed** rules are settled for v0.1; **TBD** items require decision before implementation.

---

## Chapter 01. Language Philosophy

NOVA is a general-purpose scripting language designed to be easy to learn, pleasant to read, and practical for real-world software and game engine development.

1. Easy for beginners to learn and use.
2. Familiar to experienced developers.
3. Free of unnecessary syntactic clutter.
4. Supports general software development.
5. Usable for game development.
6. Independent of any single game engine or platform, with a planned **C** implementation for portability and host-engine interoperability.

Python-like readability is a goal, but NOVA does not copy Python blindly where a different design fits better.

---

## Chapter 02. Basic Syntax

### 2.1 Indentation (**Confirmed**)
Code blocks use indentation rather than curly braces `{}`.

```nova
if speed > 100:
    print("Fast")
```

### 2.2 Semicolons (**Confirmed**)
Semicolons `;` are not used.

```nova
name = "NOVA"
speed = 200
print(name)
```

### 2.3 Colons (**Confirmed**)
Block headers (`if`, `elif`, `else`, `while`, `for`, `make`, `class`, etc.) end with `:`.

```nova
if condition:
    print("Hello")
```

### 2.4 Basic Program Structure (**Confirmed**)
```nova
name = "NOVA"
speed = 200

if speed > 100:
    print("Fast")
else:
    print("Slow")
```

---

## Chapter 03. Keywords and Reserved Words

### 3.1 Preserved Keywords (**Confirmed**)
`import`, `print`, `if`, `elif`, `else`, `while`, `for`, `return`, `class`, `break`, `continue`, `in`, `and`, `or`, `not`, `None`, `True`, `False`, `del`, `remove`

### 3.2 Changed Keywords (**Confirmed**)
`make` replaces Python's `def` for function declarations:

```nova
make greet():
    print("Hello NOVA")
```

### 3.3 Pending Keyword Changes (**TBD**)
- `except` -> `catch` (TBD)
- `raise` -> `throw` (TBD)
- Note: `pass` is **confirmed** for empty blocks (Section 6.10).

### 3.4 Additional Preserved Constructs (**Confirmed**)
- `lambda` for anonymous functions
- `global` for modifying global variables

---

## Chapter 04. Types and Variables

### 4.1 Type System (**Confirmed**)
Dynamic typing: variable types are not declared ahead of time, and a variable can be reassigned values of different types.

```nova
value = 100
value = "Hello"
value = True
```

### 4.2 Variable Declaration (**Confirmed**)
No `let` or `var` keywords; assignment creates a variable.

### 4.3 Mutability (**Confirmed**)
Variables are mutable by default.

### 4.4 Variable Scope (**Confirmed**)
Python-like scope order: **Local**, **Enclosing**, **Global**, **Built-in**.

### 4.5 Undefined Variables (**Confirmed**)
Accessing an undeclared variable must raise a clear error (e.g., `NameError`-style error).

### 4.6 Primitive & Built-in Collection Types (**Confirmed**)
`Integer`, `Float`, `String`, `Boolean`, `NoneType`, `List`, `Dictionary`, `Tuple`, `Set`.

### 4.7 Identifier Rules (**Confirmed**)
- Starts with a letter or `_` (cannot start with a digit).
- Case-sensitive.
- Cannot use reserved keywords.
- `snake_case` is recommended.

### 4.8 Constants (**Confirmed**)
No dedicated constant keyword; uppercase naming (`MAX_SPEED = 320`) is a convention only and does not prevent reassignment.

---

## Chapter 05. Operators and Expressions

### 5.1 Arithmetic Operators (**Confirmed**)
`+`, `-`, `*`, `/`, `//`, `%`, and **`^` for exponentiation** (instead of Python's `**`).

```nova
result = 2 ^ 3
print(result)  # 8
```

### 5.2 Comparison Operators (**Confirmed**)
`==`, `!=`, `>`, `<`, `>=`, `<=`.

### 5.3 Logical Operators (**Confirmed**)
`and`, `or`, `not`.

### 5.4 Compound Assignment Operators (**Confirmed**)
`+=`, `-=`, `*=`, `/=`, `//=`, `%=`.

### 5.5 String Operations (**Confirmed**)
Concatenation with `+` and repetition with `*` (e.g., `"Hi " * 3`).

### 5.6 XOR (**TBD**)
Proposed helper function `xor(a, b)` since `^` is reserved for exponentiation. Availability and exact semantics are TBD.

### 5.7 Operator Precedence Table (**TBD**)
Exact precedence order and associativity must be finalized before implementation.

---

## Chapter 06. Control Flow

### 6.1–6.2 Conditionals & Nested Conditionals (**Confirmed**)
`if`, `elif`, `else` evaluated top-to-bottom; first matching branch runs.

### 6.3–6.4 While and For Loops (**Confirmed**)
`while <cond>:` and `for <item> in <iterable>:`.

### 6.5 `range()` (**Confirmed**)
Supports `range(stop)`, `range(start, stop)`, and `range(start, stop, step)`.

### 6.6 `break` and `continue` (**Confirmed**)
Exit loop (`break`) or skip to next iteration (`continue`).

### 6.7 Nested Loops (**Confirmed**)
Loops can be nested inside other loops.

### 6.8 Ternary Conditional Expression (**Confirmed**)
```nova
status = "Fast" if speed > 100 else "Slow"
```

### 6.9 Loop `else` (**Confirmed — Not Supported**)
`else` attached to loops (`for`/`while`) is not supported.

### 6.10 Empty Code Blocks (**Confirmed**)
Use `pass`.

```nova
make future_function():
    pass
```

---

## Chapter 07. Functions

### 7.1 Function Declaration (**Confirmed**)
Declared with `make`:

```nova
make greet():
    print("Hello NOVA")
```

### 7.2–7.3 Parameters & Default Values (**Confirmed**)
Multiple parameters and default values are supported (`make greet(name="NOVA"):`).

### 7.4 Keyword Arguments (**Confirmed**)
Supported (`create_car(speed=300, name="GT3")`).

### 7.5–7.6 Variadic Arguments (**Confirmed**)
`*args` and `**kwargs` are supported.

### 7.7 Return Values (**Confirmed**)
`return` returns a value; functions without an explicit `return` return `None`.

### 7.8 Global Variables (**Confirmed**)
`global` allows modifying module/global-level variables inside a function.

### 7.9 Anonymous Functions (**Confirmed**)
`lambda` is preserved (`double = lambda x: x * 2`).

### 7.10 Recursion (**Confirmed**)
Functions can call themselves directly or mutually.