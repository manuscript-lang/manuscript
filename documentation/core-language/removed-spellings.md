+++
title = "Removed spellings"
weight = 91
+++

# Removed spellings

When Manuscript removes or renames something, the old spelling does not fail quietly. The compiler reports an error that names the new spelling, and `ms check --only types --fix` applies the change when it is mechanical.

| Old | New |
| --- | --- |
| `let x = 1` | `x := 1` |
| `if let v = expr` | `if expr != null { ... }` for a nullable, or `if v := expr { ... }` for a `Result` |
| `name: Type` in a parameter, field, enum payload, type parameter or binding, such as `fn f(a: Int)` or `x: Int := 1` | `name Type`: `fn f(a Int)`, `x Int := 1`, `[T Comparable]` |
| `fn f(a Int) Int: a` (an inline body after `:`) | `fn f(a Int) Int => a`; a longer body goes in braces |
| `fn x: x + 1`, `fn a, b: a + b`, `fn: 1` | `x => x + 1`, `(a, b) => a + b`, `() => 1`; typed closures keep `fn(a Int) Int => a + 1` |
| `Some(v): v` (an inline arm after `:`) | `Some(v) => v`; a longer arm is `Some(v) => { ... }` |
| `if c:` or `fn f() Int:` with an indented body, and `if c: stmt` | `if c { ... }`, `fn f() Int { ... }`, `if c { stmt }`; every block is braced, and `ms check --only types --fix` cannot add the closing brace |
| `x Int = 1` | `x Int := value`; a typed immutable binding uses `:=` |
| `impl Type { ... }` with methods inside | `fn Type.name(...)`, one per method |
| `fn f(ref x T)` | `fn f(x T)`; a result that is part of a parameter borrows it with no marker. `ref` is an ordinary name, so the old marker reads as a parameter `ref` followed by a stray name |
| `fn f(move x T)` (a parameter marked `move`) | `fn f(x T)`: a parameter takes its argument; write `fn f(x &T)` to borrow it. `move` stays on a receiver that is consumed (`fn move T.close()`), on a callback the callee keeps and on bundled `extern fn` parameters |
| `fn f(var x T)` (a changed parameter without `&`) | `fn f(var x &T)`: `var` borrows the argument to change it in place, so it is written `&` like every borrow |
| `filesystem()` and other host getters | import the operation, such as `read_file` from `@std/os/fs.ms` |
| `@std/concurrency/flow.ms` | `@std/concurrency/resilience.ms` |
| `text.byte_length()` | `text.length()`, which counts bytes |
| `Result[T, Error]` in a type | `T!`: `fn f() Int!`, `(fn() Int)!` |
| `Result[Int].ok(1)`, `Result.error(cause)` and `Result.ok(v)` match arms | bare `ok(1)`, `error(cause)` and `ok(v)` arms; when nothing else gives the success type, annotate the binding: `r Int! := error(cause)` |
| `T!E` and `Result[T, E]` with a failure type of your own | `T!` with `error(Error("...", kind: ...))`; the failure is always `Error`, so tell failures apart by `kind`, or return a plain enum when every outcome is expected |
| `list.get(i)` | `list[i]`: a negative index or one past the last element faults, as `get` did; `list.get_or(i, default)` supplies a fallback |

`ms check --only types --fix` rewrites every row except eight (braced blocks, `move` parameters, closures with parameters, `impl` blocks, host getters, a failure type of your own, a qualified result case and `list.get(i)`), because the new spelling depends on the program. Each row has a test in `tests/checks/removed/`, run by `make removed-check`, which checks both the error and the fix. A change that removes or renames a spelling adds its row and its test.
