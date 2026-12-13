---
name: manuscript
description: Write, check, test, and revise idiomatic Manuscript programs. Use for .ms source, Manuscript APIs, ownership, errors, streams, and compiler diagnostics.
---

# Write Manuscript

Written for Manuscript {{MS_VERSION}}. Compare with `ms --version`; when they differ, download the skill of your compiler's release. Manuscript is in beta: what the stability page lists is frozen; everything else may change.

Manuscript is small, explicit and value-oriented: records and enums hold data, functions hold behavior, errors and absence are values, and every value has one owner. Read [Idioms](references/idioms.md) before writing: it holds thirteen complete programs to copy. Use exact names from [Standard calls](references/standard-calls.md). Before implementing a parser, codec, format, crypto, HTTP, archive, or data structure, run `ms search <topic>` (or bare `ms search` to list modules) — the standard library already ships JSON, YAML, TOML, XML, HTML, CSV, PNG/JPEG/BMP/PPM images, crypto, HTTP/WebSocket, regex, archives, and more.

## Compile on the first build

Nearly every failed first build is an ownership slip. The model is small: **a parameter moves its argument unless it is written `&T` (borrow) or `var` (change in place); `.clone()` is the only copy.** Nothing copies behind your back, so the compiler tells you where an owner is missing.

1. **Pass values plainly; the signature says how they are used.** A parameter `p T` takes its argument (the caller's name is dead afterwards); `p &T` only reads it and the caller keeps it; `var p &T` changes it in place. A scalar (`Int`, `Float`, `Bool`, payload-free enum) copies and takes no `&`. Call sites never write `&`, `var` or `move`: `show(&cart)` is wrong, `show(cart)` and `archive(cart, history)` are right.
2. **A value moves at its last use.** Storing it in a field, a collection or a by-value parameter (`p T`) takes it; after that the old name is dead ("moved here but used again"). Do not use `.clone()` to silence an ownership error: it allocates and hides a design flaw. Borrow (read in place, index instead of holding a piece), then move at the last use, then keep a view (`&` result, `Bytes.view`). A loop variable, `split` piece, element read or `&T` parameter is a borrow, so storing one needs an owner: take the parameter by value (`p T`), keep an index, or restructure. Int, Float, Bool and payload-free enums copy and never need it.
3. **A result that is part of an argument says so.** `fn hold User.name() &String => self.name` returns a borrow of the receiver; `fn first(hold xs &List[T]) &T?` of the argument. `hold` marks the argument the result keeps using, `&` marks the result, written with no space (`&List[Int]`; bounds like `Hashable & Clonable` keep spaces). While such a result is alive, the owner cannot change. A result without `&` is a new value: prefer a `&` result with `hold`; build or clone a new value only when the caller must own it. A parameter of function type takes no `hold` or `&`; it says `move` only when the callee stores or returns the callback.
4. **Mutation is declared.** A local you change is `var`; `x := e` is immutable and cannot be assigned, appended to or have a `fn var` method called. A method that changes `self` is `fn var Type.m`; a function that changes a parameter takes `var p &T`. `var y = x.part` borrows `x.part` exclusively, so changes reach `x`; `var y = x.part.clone()` is independent.
5. **Absence and failure.** `T?` is tested with `x == null` / `x != null` (an `if v := x` unwraps a Result, never a nullable), defaulted with `x or d`, turned into an error with `ok_or(x, Error("what"))?`. `T!` is a `T` or an `Error` (nothing else may follow the `!`, and there is no `Result[...]` spelling); return `ok(v)` or `error(Error("what"))`; `?` unwraps or returns early.
6. **Shapes.** Every `fn` has a result type (`Void` if none); a block is never empty (no `pass`); comments are `//`; `not x`, `==`, `} else if c {`. An empty `[]` or `{}` needs a type from context: `xs List[Int] := []`, `Map[String, Int]()`.

```manuscript
fn tally(lines &List[String]) Map[String, Int] {
    var counts = Map[String, Int]()

    for line in lines {
        for word in line.split(" ") {
            counts[word.clone()] = counts.get_or(word, 0) + 1
        }
    }

    return counts
}
```

`lines` and `word` are borrowed, so the key stored in `counts` is a `.clone()`; `counts` is new, so `return counts` moves it.

## Write it this way

- **Data:** a `type` for facts, an `enum` for states, `match` covering every case. Defaults and named arguments instead of builder code.
- **Transformation:** a pipeline (`xs.filter(f).map(g).sum()`) to derive values; a `for` loop to build a Map or change a `var`. A named function beats a one-use closure.
- **Ownership:** borrow when reading, `var` when changing, `move` when storing. Fix ownership errors by borrowing in place, moving at the last use, keeping a view or an index, or restructuring; never add `.clone()` just to compile.
- **Short forms:** `print(x)`, not `stdout().write`. `0..n`, `[0].repeated(n)`, `.map`, `.filter`, `.any`, `.all`, `.sum()`, `xs.extend(ys)` instead of loops that build or accumulate. `x := if c { a } else { b }`, `m.get_or(k, d)`, `xs[i]`, `s.is_empty()`, `a.max(b)`, `for _round in` for an unused name, `"""` for multi-line text.
- **Failure:** `T!` for what can fail, `return ok(v)` / `return error(Error("what"))`, `?` to propagate, and in a test `f()?` to read a Result. `T?` when absence is normal. Do not write `call().get()` as a statement (it faults on error): use `call()?` (`main` may return `Void!`), or `void call()` to ignore the outcome.
- **Waiting:** no `async`. A waiting call returns a Promise already running; start several, `wait_all` them. Streams are read with `for line in lines(stream)`. Share state through one owner and a pipe.
- **Tests:** `test "name" { ... }` blocks beside the code, run by `ms test`.

## Syntax card

A body is a `{ ... }` block, formatted with tabs by `ms fmt`; indentation carries no meaning. A module contains imports and declarations; `main` is its entry point. Fields belong inside `type`; methods sit beside it with implicit `self`; `fn var` permits receiver mutation, `fn hold` returns a borrow of the receiver, `fn move` takes it.

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
type Counter {
    n Int = 0
    label String = "count"
}

fn var Counter.add(value Int) Void {
    self.n += value
}

fn hold Counter.name() &String => self.label

fn Counter.value() Int => self.n

fn relabel(var counter &Counter, label String) Void {
    counter.label = label
}

fn main() Void! {
    value := ok_or("42".parse_int(), Error("expected an integer"))?
    var counter = Counter()
    counter.add(value)
    relabel(counter, "total")
    print(f"{counter.name()}: {counter.value()}")
}
```

- Bindings: `x := e` (immutable, `x T := e`), `var x = e` (mutable). Types: Int, Float, Bool, String, Void; literals `true`, `false`, `void`. A name is followed by its type with no colon: `fn f(x Int)`, `n Int := 3`, `[T Comparable]`; names of one type share it: `width, height Int`; a mode before the group covers all of it (`hold left, right T`).
- Functions: `fn f(x Int, n Int = 1) Int { ... }`, called `f(2, n: 3)`; labels are optional. A one-expression body is `=>`: `fn double(x Int) Int => x * 2`. Closures: `x => x + 1` where a callback type is known, `(a, b) => a + b`, typed `fn(n Int) Int => n * 2`; a longer body is `x => { ... }` with explicit `return`. Function types are `fn(Int) Int`. Generics: `fn id[T](x T) T`, bounds `[T Comparable]`, several `[T Hashable & Clonable]`.
- Control: `if`/`else if`/`else`, `while`, `for x in xs { ... }`, `for i in 0..n { ... }` (excludes n), `break`, `continue`, `and or not`. Early exits: `if c { return x }`. Expression form: `if c { a } else { b }`.
- Collections need no import: `[1, 2]`, `Map[String, Int]()`, `Set[Int]()`, `{"a": 1}`. `m.get(k)` is a nullable borrow; `m.get_or(k, d)` has a fallback. A List has no `get`: `xs[i]` is the element (a negative or too-large index faults; the last element is `xs[xs.length() - 1]` or `xs.last()`), `xs.get_or(i, d)` has a fallback. `xs.slice(a, b)` is a borrowed Result that is an error when `b` is past the end (no clamping); `String.slice(a, b)` is a plain String. `xs.first()`, `m.keys()`, `s.split(",")` borrow their receiver: use them in place or `.clone()` to keep them.
- Imports: `import name from "./other.ms"` and `import sqrt from "@std/math/math.ms"`; `export` shares a declaration; `ms search <name>` prints a name's import line.
- `enum Choice { ... }` with cases `Empty` and `Value(n Int)`, built `Choice.Value(2)`, matched with arms `Empty =>`, `Value(n) =>`, `_ =>`. Keep `match` flat: bind with an early exit, use `?`, or call a small helper.
- Text: `"plain"` never interpolates (braces are literal), `f"total {n}"` interpolates, `r"\d+"` is raw, `"""` and `r"""` open multi-line text on the next line.
- Effects: a function is pure unless a comment permits what it reaches. `main` and `test` may do anything; any other function that prints, reads a file, the clock or the network needs `// ms: allow_effect std.console.write` (`std.fs.read`, `std.fs.write`, `std.clock.read`, `std.net...`) above it, and so does each caller on the way. Lint reports a missing one as a warning that names the exact line.
- Iteration over your own data: a record with a `&` field (a *look*) and `fn var next() &T?` works in `for` with no copies. There is no stdlib cursor type; write the record when you need one.
- Not in the language: no `let`, no `assert` (import `expect_equal`, `expect_true` from `@std/test/test.ms`, call with `?`), no `x is Case` (use `match`), no static or constructor methods (write a free function `new_store()`), no `fn var` on a free function (use `var` on the parameter), no `export` on methods (they travel with the type), no tuples (a `type`), no references to functions (a function is not a value to borrow or move). An unused binding is an error: write `_name`. Closeable values clean up at scope end; there is no GC.

## Compiler rules

Four rules cover most compiler errors; an error that names one is that rule.

1. **One owner.** "Moved here but used again" means move only at the last use (reorder, or read before the store). "Is a borrow, not an owner" means the value is borrowed: take the parameter by value (`p T`) so the caller hands it over, or read it in place. "Parameter is not declared var" means write `var p &T` in the signature. While a binding borrows from `xs` (`it := xs[0]`, `for x in xs`), do not change `xs`.
2. **`?` unwraps a Result or a nullable.** It leaves the function on error or absence: the function must return a matching Result, or a nullable/`Void` for a nullable. `s.parse_int()` is `Int?`: `ok_or(s.parse_int(), Error("bad number"))?` in a `Result` function. A Result is never dropped; `_done := f(x)?` when its value is unused. `r?.abs()` unwraps then calls.
3. **Names are exact.** Never translate: `xs.append(x)` not `push`, `contains` not `contains_key`, `pop` not `remove_last`, `is_error` not `is_err`, `x.length()` not `x.len`, `x == null` not `x.is_none()`. A nullable needs no wrapper: `return value`, never `some(value)` (absent is `null`).
4. **Shapes are fixed.** A body is a `{ ... }` block after its header, even for one statement. `for _i in xs` (a bare `_` is no name). Records, not tuples; `List[Int]`, not `List<Int>`; `not x`, not `!x`. Reserved words (`type`, `test`, `fn`, `var` ...) are never names.

## References by task

- Start here: [Idioms](references/idioms.md) (thirteen complete programs), [Standard calls](references/standard-calls.md) (every prelude call, exact), [Standard modules](references/standard-modules.md) (which `@std` module exports which names, for imports).
- Language: [Program structure](references/program-structure.md), [Projects, ms.toml and packages](references/projects-and-packages.md), [Values and control](references/values-and-control.md), [Types and functions](references/types-and-functions.md).
- Data and failure: [Collections and pipelines](references/collections-and-pipelines.md), [Errors and optionals](references/errors-and-optionals.md), [Ownership and cleanup](references/ownership-and-cleanup.md).
- Concurrency and services: [Effects and concurrency](references/effects-and-concurrency.md), [Servers and state](references/servers-and-state.md).
- Checking: [Validation](references/validation.md) (the `ms` commands, tests, a wrong/right table of habits from other languages).

## Commands

`ms check <file.ms>` reports types, formatting and lint together; `--test` also runs the tests and `--deny-warnings` fails on lint warnings. `ms fmt` formats, `ms run main.ms -- in.json out.json` runs with arguments, `ms test` runs `test` blocks. `ms search <words>` prints signatures and import lines; bare `ms search` lists all standard modules. Inside a project the target defaults to `./ms.toml`.
