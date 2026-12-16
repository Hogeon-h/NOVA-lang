# NOVA Language Specification v0.4.2

**Status:** Reference specification for the v0.4.2 pre-release. This document describes the language implemented by the NOVA C runtime. It does not promise compatibility for behavior explicitly marked as limited or unspecified.

## 1. Language Model

NOVA is a dynamically typed, indentation-based scripting language. A source file consists of statements evaluated from top to bottom. Values and functions can persist in an evaluator's global environment across host evaluation calls.

This specification describes the v0.4.2 implementation. It does not define bytecode, a stable binary ABI, or behavior for unsupported syntax.

## 2. Source and Lexical Rules

### 2.1 Lines and blocks

- A newline normally ends a statement. Newlines inside `()`, `[]`, or `{}` may continue an expression.
- `#` begins a comment that continues to the end of the line.
- Blocks begin after `:` and are delimited by indentation. A block must be indented further than its parent and dedent to a previously used level.
- Tabs count as four indentation columns. Mixing tabs and spaces on one indentation prefix is an error. For portable source, use spaces consistently.
- Blank lines and comment-only lines do not change indentation.
- A block may not exceed 64 indentation levels.
- Semicolons are not statement separators.

### 2.2 Identifiers and keywords

Identifiers are case-sensitive. They begin with a letter or `_` and continue with letters, digits, or `_`. ASCII identifiers are the portable form.

The lexer reserves `make`, `if`, `elif`, `else`, `while`, `for`, `in`, `to`, `try`, `catch`, `class`, `lambda`, `return`, `pass`, `break`, `continue`, `and`, `or`, `not`, `True`, `False`, and `None`.

`const`, `enum`, `global`, `import`, `match`, `throw`, and `assert` are recognized as statement forms by the parser rather than as lexer-reserved words. In particular, `match` may also be used as an identifier.

### 2.3 Literals

- Numbers include decimal integers, decimal fractions, exponent notation, and hexadecimal notation such as `0xff`. All numbers use the runtime's `number` type; there is no distinct integer type.
- Boolean literals are `True` and `False`. The null-like value is `None`.
- Strings may use single quotes, double quotes, or triple double quotes for multiline text. Strings are UTF-8 text; indexing, slicing, iteration, `len`, `find`, and `count` use character positions rather than byte positions.
- An f-string has the form `f"text {expression:spec}"`. A format spec may include alignment, sign, zero fill, width, grouping, precision, and a type such as `f`, `e`, `g`, `d`, `%`, `x`, or `s`. Unsupported specs raise a runtime error.
- Lists use `[...]`; dictionaries use `{key: value, ...}`. Trailing commas and multiline literals are supported.

```nova
speed = 120
status = "Fast" if speed > 100 else "Normal"
assert status == "Fast"
assert -7 % 3 == 2
```

## 3. Values, Variables, and Scope

### 3.1 Value types

The runtime values are `none`, `bool`, `number`, `string`, `list`, `dict`, `func`, `class`, and `instance`. Native and bound functions are reported as `func` by `type()`. There are no separate tuple or set values.

Comma-separated return values and right-hand sides used for unpacking are represented as lists. For example, `return x, y` returns a two-element list, and `a, b = value` unpacks an iterable into two variables.

### 3.2 Truth values

`None`, `False`, numeric zero, NaN, the empty string, the empty list, and the empty dictionary are false in conditions. Other values are true.

### 3.3 Binding and scope

- Assignment creates a binding if one does not already exist. Variables are mutable and may be rebound to values of another type.
- Name lookup follows the current lexical environment, its enclosing environments, and then the evaluator's globals and built-ins.
- Assignments in a function bind in that function's environment unless the name is declared with `global`. NOVA has no `nonlocal` declaration.
- A `global` statement may name one or more variables. Rebinding a global from a function requires `global`; mutating an existing list or dictionary value does not.
- Reading an undefined name raises a runtime error.
- `const NAME = expression` binds a constant. Rebinding that name in the same environment raises a runtime error. A nested environment may shadow the name.

### 3.4 Lists and dictionaries

Lists are ordered sequences and dictionaries preserve insertion order. Dictionary keys may be strings, numbers, booleans, or `None`; keys of different value types remain distinct.

Lists and dictionaries use reference counting and copy-on-write mutation. Assignment and argument passing can share their storage; a mutation detaches shared storage so that aliases retain value-like behavior. Class instances, by contrast, are shared by reference.

Strings, lists, and dictionaries support indexing. Negative indices count from the end. Slices support omitted bounds and a step, including a negative step. Out-of-range indexing and invalid assignments raise runtime errors.

```nova
original = [1, 2]
changed = original
changed[0] = 9
setup = {"grip": 1.2}
setup["grip"] += 0.1
assert original == [1, 2]
assert changed == [9, 2]
assert setup["grip"] > 1.29 and setup["grip"] < 1.31
```

## 4. Expressions and Operators

Expressions include literals, names, list and dictionary literals, lambdas, calls, property access, indexing, slices, f-strings, list comprehensions, and conditional expressions.

The following table gives precedence from highest to lowest. Operators on a row have the same precedence; binary arithmetic, bitwise, logical, and comparison operators associate left-to-right, except exponentiation, which associates right-to-left.

| Precedence | Operators/forms |
|---|---|
| 1 | Call `f(...)`, index/slice `a[i]`, property `a.name` |
| 2 | Exponentiation `^` |
| 3 | Unary `+`, `-`, `not`, `~` |
| 4 | `*`, `/`, `//`, `%` |
| 5 | `+`, `-` |
| 6 | Shifts `<<`, `>>` |
| 7 | Bitwise `&` |
| 8 | Bitwise `|` |
| 9 | Comparisons `==`, `!=`, `<`, `<=`, `>`, `>=`, `in`, `not in` |
| 10 | `and` |
| 11 | `or` |
| 12 | Conditional expression `value if condition else value` |

`^` is exponentiation, not XOR. Use `xor(a, b)` for exclusive OR. Comparison chains such as `a < b < c` are supported. `and`, `or`, and conditional expressions short-circuit.

`%` follows Python's sign convention (`-7 % 3` is `2`). `/` performs division; `//` performs floor division. String `+` concatenates strings, and string `*` repeats a string by a numeric count.

Bitwise operators are `&`, `|`, `~`, `<<`, and `>>`. Membership checks list elements, dictionary keys, or string substrings, according to the right operand's type.

Compound assignment supports `+=`, `-=`, `*=`, `/=`, `//=`, and `%=` on names, list/dictionary indices, and object properties where the operation is valid for the value types.

## 5. Statements and Control Flow

### 5.1 Conditional and loop statements

`if` supports `elif` and `else`. `while` repeats while its condition is true. `for name in iterable` iterates lists, dictionary keys, and strings; multiple loop names support unpacking.

`for i in range(...)` iterates lazily and does not first construct a list. `range(stop)`, `range(start, stop)`, and `range(start, stop, step)` are supported. When used as a list value, `range` is limited to 10,000,000 items.

`for i in start to end` is an inclusive numeric loop. `break` exits the nearest loop and `continue` advances it. Loop-level `else` clauses are not supported. `pass` is an empty statement.

```nova
total = 0
for i in 1 to 5:
	total += i
assert total == 15
```

### 5.2 Unpacking and comprehensions

Plain-name assignment supports unpacking, for example `a, b = pair`. The number of targets must match the unpacked values. List comprehensions have the form `[expression for name in iterable if condition]`; tuple-like loop variables are supported.

### 5.3 Match

`match expression:` contains indented `case` blocks. A case may list alternatives with `|` or `,`; `case _:` is the wildcard case. Patterns are expressions compared with the subject; pattern binding and guards are not supported.

### 5.4 Enumerations

`enum Name:` creates a constant dictionary mapping member names to numeric values. An implicit value is zero for the first member and one greater than the preceding value. An explicit `NAME = expression` sets a member's value; the next implicit member increments that value.

```nova
enum Mode:
	ARCADE
	SIM

match Mode.SIM:
	case Mode.ARCADE:
		selected = 0
	case Mode.SIM:
		selected = 1
assert selected == 1
```

## 6. Functions and Classes

### 6.1 Functions

Functions are declared with `make name(parameters):`. Parameters may have default values, be supplied by keyword, or use `*name` and `**name` to collect extra positional and keyword arguments. Calls may expand positional iterables with `*` and dictionaries with `**`.

The runtime reports duplicate values, unknown keywords, missing required arguments, non-string keyword names, and invalid argument ordering as errors. Functions without an explicit return value return `None`. `lambda parameters: expression` creates an anonymous function. Functions and lambdas capture their lexical environment and may escape it as values.

```nova
make adder_for(amount):
	return lambda value: value + amount

make scale(value, factor=2):
	return value * factor

add_five = adder_for(5)
assert add_five(7) == 12
assert scale(3, factor=4) == 12
```

### 6.2 Classes

`class Name:` declares a class. A class may have one base class: `class Child(Parent):`. The class body contains `make` methods, `pass`, or a string docstring; arbitrary class-level assignments are not supported.

Constructing a class creates an instance and calls its `init` method when present. Calling a method through an instance supplies that instance as the first argument; methods conventionally name it `self`. Inherited methods are available on derived instances. `super().method(...)` invokes the parent implementation from a method; `Class.method(instance, ...)` calls a method directly.

Instances are identity-based reference values. Assigning an instance to another variable does not clone it. Properties are created by assignment, for example `self.speed = speed`.

```nova
class Vehicle:
	make init(self, speed):
		self.speed = speed
	make current_speed(self):
		return self.speed

class Car(Vehicle):
	make boost(self, amount):
		self.speed += amount

car = Car(90)
car.boost(10)
assert car.current_speed() == 100
```

## 7. Errors and Recovery

`try:` must be followed by `catch:` or `catch name:`. The catch block receives the error message as a string when a name is supplied. There is no `finally` clause or multiple-catch syntax.

`throw value` raises a catchable error; its message is the textual form of the value. `assert condition` raises when the condition is false; an optional second expression supplies the assertion message. Runtime errors, thrown values, and assertions are classified separately. `error_type()` and `error_code()` return metadata for the most recent error, or `None` when no classification is available.

Errors raised inside a handled `try` block are not printed to standard error. An uncaught runtime error is reported to standard error and causes the current evaluation to fail. A host may evaluate the same evaluator again after an error; each host evaluation resets per-call error and step state. The previous error metadata remains available until replaced or the evaluator is freed.

Parser errors fail the source evaluation. Step-limit exhaustion is an abort and cannot be caught by `try`/`catch`.

```nova
try:
	throw "bad input"
catch message:
	assert message == "bad input"
```

## 8. Modules

`import "relative-file.nova"` evaluates another source file once per evaluator and exposes its global definitions to the importing program. Import is disabled by default for the C host; configure it with `nova_host_set_import_dir`. The command-line runner sets the import directory to the script's directory.

The v0.4.2 implementation rejects absolute paths and paths containing `..`, limits an import name to 200 bytes, and stops reading an imported source after 8 MiB. These lexical path checks are not a filesystem sandbox; hosts requiring isolation must enforce it outside NOVA.

```nova
import "spec_helper.nova"
assert double(21) == 42
assert SPEC_LIMIT == 7
```

## 9. Standard Library

The evaluator registers these built-ins. Methods on values provide the corresponding method forms where applicable.

- Core and conversion: `print`, `type`, `str`, `num`, `len`, `isinstance`, `format`.
- Lists and collections: `range`, `push`, `pop`, `clear`, `contains`, `insert`, `index`, `remove`, `slice`, `reverse`, `count`, `find`, `unique`, `sort`, `sorted`, `sum`, `min`, `max`, `keys`, `values`, `items`, `get`, `merge`.
- Strings: `upper`, `lower`, `trim`, `strip`, `pad_left`, `pad_right`, `split`, `replace`, `join`, `starts_with`, `ends_with`, `repeat`.
- Functional and collection helpers: `map`, `filter`, `any`, `all`, `flatten`, `chunk`, `zip`, `enumerate`, `set_union`, `set_intersection`, `set_difference`.
- Math: `abs`, `floor`, `ceil`, `round`, `xor`, `sqrt`, `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `atan2`, `exp`, `log`, `log10`, `pow`, `hypot`, `clamp`, `lerp`, `sign`, `deg`, `rad`; constants `pi`, `e`, and `inf`.
- Random: `random`, `randint`, `uniform`, `choice`, `shuffled`, `seed`.
- Error metadata: `error_type`, `error_code`.

Exact argument counts, optional arguments, and type requirements are checked at runtime. Invalid calls raise runtime errors.

## 10. Runtime Limits

- The CLI and host file-evaluation API limit source files to 64 MiB.
- Indentation depth is limited to 64 levels.
- A range materialized as a list is limited to 10,000,000 items.
- The evaluator stops recursive calls at a maximum call depth of 1,000 or when its configured C-stack budget is exceeded, whichever occurs first. The default non-sanitized stack budget is 512 KiB; the sanitizer build uses 4 MiB. Builds may override `NOVA_MAX_STACK_BYTES`.
- A host may set a statement limit with `nova_host_set_step_limit`. Zero disables the limit, which is also the default. The limit applies independently to each host evaluation or host function call.

The v0.4.2 C runtime does not promise thread safety. Hosts must not concurrently enter the same evaluator, and must provide synchronization for shared host data and native callbacks.

## 11. C Host API

The public C interfaces are declared in `src/nova_host.h` and `src/eval.h`. Initialize each evaluator with `nova_evaluator_init` and release it with `nova_evaluator_free`.

| Function | Contract |
|---|---|
| `nova_host_register_fn(eval, name, fn)` | Register a native function in the evaluator's globals. |
| `nova_host_set_userdata(eval, data)` / `nova_host_get_userdata(eval)` | Store and retrieve host-owned evaluator context. The callback receives this pointer as `user_data`. |
| `nova_host_eval_string(eval, source)` | Evaluate source; return nonzero only on success. Globals persist between calls. |
| `nova_host_eval_file(eval, path)` | Read and evaluate a source file; return nonzero only on success. |
| `nova_host_set_number` / `nova_host_get_number` | Set or read a numeric global. Getters return zero if unavailable or of another type. |
| `nova_host_set_string` / `nova_host_get_string` | Set or read a string global. The returned character pointer is borrowed from the evaluator, must not be freed by the host, and may be invalidated when that global is replaced or the evaluator is freed. |
| `nova_host_call_func(eval, name, argc, argv, out)` | Call a global function, class, or native/bound function. Returns nonzero on success. If `out` is non-NULL, the caller owns the returned `NovaValue` and must release it with `nova_free_value`. |
| `nova_host_set_step_limit(eval, n)` | Set the per-host-call statement limit; `n <= 0` disables it. |
| `nova_host_set_seed(eval, seed)` | Set the evaluator-local random seed. |
| `nova_host_set_import_dir(eval, dir)` | Set the import root; `NULL` disables imports. The runtime copies the path. |

A native callback has type `NovaValue callback(NovaEvaluator *eval, int argc, const NovaValue *argv, void *user_data)`. The argument array is borrowed for the duration of the callback. Return a `NovaValue` created with the public constructors in `eval.h`; do not return a value whose storage has already been freed. Call `nova_raise` or `nova_raise_typed` to report a catchable error from native code.

`NovaEvaluator` and `NovaValue` are public C structs, not an opaque stable ABI. Recompile host code and bindings against the headers shipped with the runtime version in use.

## 12. Unsupported or Unspecified

The v0.4.2 language does not provide tuples, sets, `nonlocal`, loop `else`, `finally`, multiple inheritance, class-level data declarations, or guarded/destructuring match patterns. Unicode identifiers, exact floating-point behavior across platforms, concurrent access, and binary ABI compatibility are unspecified.