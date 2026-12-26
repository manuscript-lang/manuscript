---
name: manuscript
description: Write, check, test, and revise idiomatic Manuscript programs. Use for .ms source, Manuscript APIs, ownership, errors, streams, and compiler diagnostics.
---

# Write Manuscript

Written for Manuscript {{MS_VERSION}}. Compare with `ms --version`; when they differ, download the skill for your compiler's release.

## Workflow (discover first, iterate tight)

1. **Discover stdlib before writing.** Before implementing a parser, codec, format, crypto, HTTP, archive, or data structure, run `ms search <words>` (bare `ms search` lists all standard modules; `ms search List`, `ms search String.split`, `ms search fs.read_file`, or `ms search png` open exact pages with signatures, `import` lines, and `effects:`). The standard library ships JSON, YAML, TOML, XML, HTML, CSV, PNG/JPEG/BMP/PPM images, crypto, HTTP/WebSocket, regex, archives, and more.
2. **Check and fix in one loop.** Run `ms check` (types + formatting + lint; add `--test` to run tests, `--deny-warnings` to fail on warnings). Run `ms check --only verify` to machine-check `verify` blocks, `invariant()`, and `transition(next)` proofs in Lean 4. Apply mechanical fixes with `ms check --only types --fix` or `ms check --only lint --fix`, format with `ms fmt`, run tests with `ms test`, and run programs with `ms run main.ms -- arg1 arg2`. Inside a project, the target defaults to `./ms.toml`.

## Core rules

1. **Ownership (`p T` moves, `p &T` borrows, `var p &T` mutates).**
   - A plain parameter `p T` takes ownership (caller's name is dead afterwards); `p &T` borrows read-only; `var p &T` mutates in place. Scalars (`Int`, `Float`, `Bool`, payload-free enums) copy and take no `&`. Call sites never write `&`, `var`, or `move`.
   - `.clone()` is the only copy — never add it blindly to silence an error. Prefer borrowing in place, moving at the last use, keeping an index, or returning a view (`fn hold User.name() &String`, `fn first(hold xs &List[T]) &T?`). A loop variable, `split` piece, element read (`xs[i]`), or `&T` parameter is a borrow: storing one in a field/collection needs an owner (`.clone()`, take by value `p T`, or restructure). While a borrow is live, do not mutate its owner.
   - Function-typed parameters take no `hold` or `&`; write `move` only when the callee stores or returns the callback. `Closeable` values clean up at scope end; there is no GC.
2. **Mutability, Types, Enums & Methods.**
   - `x := e` (or `x T := e`) is immutable; `var x = e` is mutable. Module constants are `NAME := value`.
   - Fields live in `type Name { field Type = default }`; methods live at module scope beside it with implicit `self`: `fn Type.m(...)` reads, `fn var Type.m(...)` mutates, `fn hold Type.m(...) &T` borrows `self`, `fn move Type.m(...)` consumes `self`.
   - `enum Choice { Empty; Value(n Int) }` (one case per line), built `Choice.Empty` / `Choice.Value(2)`, matched exhaustively with `match c { Empty => ...; Value(n) => ...; _ => ... }`. Keep `match` flat (early returns, `?`, or small helpers).
   - Imports & modules: `import name from "./other.ms"`, `import sqrt from "@std/math/math.ms"`, `export` shares types/enums/interfaces/functions (methods travel with their type; never `export` a method).
3. **Absence (`T?`) and Failure (`T!`).**
   - `T?` has no methods: test `x == null` / `x != null`, default with `x or d`, convert to `Result` with `ok_or(x, Error("..."))?`, return plain `v` or `null` (no `some(...)`). `if v := x` unwraps a `Result`, never a nullable.
   - `T!` is `T` or `Error` (no `Result[...]` spelling): return `ok(v)` / `error(Error("..."))`, propagate with `?` (or `r?.method()`), or unwrap with `if v := r { ... } else { ... }` (where `r.err()` reads the `Error`). Never drop a `Result` (`_done := f()?` or `void f()`); never call `.get()` as a statement.
4. **Functions, Closures & Syntax.**
   - Bodies are `{ ... }` blocks (never empty; formatted with tabs by `ms fmt`); one-expression bodies use `=>`. Every `fn` declares its return type (`Void` if none). No colons on types: `fn f(x Int, n Int = 1) Int`, `width, height Int`, `hold a, b &T`, generics `fn id[T Comparable](x T) T`, multiple bounds `[T Hashable & Clonable]`. Call labels are optional: `f(2, n: 3)`.
   - Closures: `x => x + 1` (when callback type is known), `(a, b) => a + b`, typed `fn(n Int) Int => n * 2`, multi-line `x => { ... }` with explicit `return`. Function types: `fn(Int) Int`.
   - Control & operators: `and`, `or`, `not` (no `!x`, `&&`, `||`), `if`/`else if`/`else`, `if c { a } else { b }`, `while`, `for x in xs`, `for i in 0..n` (excludes `n`), `for _i in xs` (bare `_` is not a name), `break`, `continue`.
   - Text: `"plain"` never interpolates, `f"total {n}"` interpolates (`\{` for literal brace), `r"\d+"` is raw, `"""` / `r"""` open multi-line text on the next line. Comments are `//`.
   - Not in the language: no `let`, `assert`, tuples (use `type`), `x is Case` (use `match`), `List<Int>` (use `List[Int]`), static methods (use free functions), or `fn var` on free functions. Unused bindings are errors (prefix with `_name`).
5. **Collections & Exact Names.**
   - Built-in without imports: `[1, 2]`, `{"a": 1}`, `Map[String, Int]()`, `Set[Int]()` (empty `[]`/`{}` need type context). `xs[i]` / `xs.get_or(i, d)` (List has no `get`), `m.get(k)` / `m.get_or(k, d)`. `xs.slice(a, b)` returns `&List[T]!` (no clamping); `String.slice(a, b)` returns `String`. Decode UTF-8 with `ok_or(bytes.decode_utf8(), Error("not UTF-8"))?`.
   - Never translate names: `xs.append(x)` not `push`, `m.contains(k)` not `contains_key`, `xs.pop()` not `remove_last`, `r.is_error()` not `is_err`, `x.length()` (returns `UInt`, always `()`) not `x.len`, `xs.is_empty()`, `s.upper()`/`s.lower()`, `xs.extend(ys)`, `xs.filter(f).map(g).sum()`.
6. **Effects, Concurrency, Tests & Verification.**
   - Functions are pure by default; `main` and `test` may do anything. Other functions reaching I/O/clock/net need `// ms: allow_effect <effect>` (e.g. `std.fs.read`, `std.console.write`) above the function or file.
   - No `async`: waiting calls return a running `Promise`; await with `.wait()` or `wait_all`. Streams iterate with `for line in lines(stream)`. Custom iterators are look records with a `&` field and `fn var next() &T?`.
   - Write `test "name" { ... }` blocks beside code; import `expect_equal`, `expect_true`, etc. from `@std/test/test.ms` and call with `?`.
   - Prove properties for all symbolic inputs with `verify "name" { ... }` (`given[T]()`, `require`, `prove` from `@std/test/verify.ms`), `fn T.invariant() Bool`, and `fn T.transition(next T) Bool`, checked via `ms check --only verify` (zero runtime cost; stripped from binaries). See [Verification](references/verification.md).
7. **Performance (zero-copy borrows, in-place growth, pre-sizing).**
   - **Borrow, never copy for reads**: pass `&T` directly (never `x.clone()` into a `&T` parameter, onto a read-only method, or on a scalar, `MSL164`); use `s.view(a, b)` over `s.slice(a, b)`, `s.view_bytes()` over `s.to_bytes()` (`MSL165`), and `s.scalar_length()` over `s.chars().length()` (`MSL170`). `for x in s.split(sep)`, `s.lines()`, and `s.chars()` step in place with zero heap allocation; read-only `parts := line.split(sep)` (only `.length()` and `parts[i]`) uses a stack buffer. Return borrows (`fn hold ... &T`) or look records (`type Cursor { buf &Bytes; at UInt }`) instead of cloning slices.
   - **Grow and mutate in place**: strings grow in place with spare room — build text with `var out = ""; out += piece` (pre-size with `out.reserve(n)` when length is known; do **not** collect into `List[String]` just to `.join("")`, `MSL172`). Build byte buffers with `BytesBuilder` from `@std/bytes.ms`. Pre-size containers before known-length loops with `List[T](reserve: n)`, `m.reserve(n)`, `s.reserve(n)`, or `b.reserve(n)` (`MSL169`). Prefer in-place `xs.sort()`, `xs.reverse()`, `xs.retain(f)`, `xs.extend(ys)` over allocating copies; look up maps once (`v := m.get(k); if v != null`, `MSL171`) and update entries in place (`if var n = m[k]? { n += 1 } else { m[k.clone()] = 1 }`, `MSL168`).
   - **List queries.** Use `xs.count(f)` for `xs.filter(f).length()`. Follow the suggestions from `ms check --only lint` for other rewrites. If `f` is pure and stopping at the first match is safe, replace `xs.filter(f).is_empty()` with `not xs.any(f)` or `xs.filter(f).first()` with `xs.find(f)` (`MSL166`).
   - **Borrowed results.** When the list supports `min` and `max`, use `xs.min()` for `xs.sorted().first()` (`MSL167`). Use `xs.max()` for `xs.sorted().last()` only when tied maxima are indistinguishable. On ties, `max()` picks the first maximum and `sorted().last()` picks the last. Keep the original chain if borrowing from `xs` with `find`, `min` or `max` would conflict with a move or mutation.
   - **Hot paths, SIMD, constants & I/O.** Simple `.filter().map().sum()` chains fuse into one loop. Use `Simd[T, N]` (up to 512 bits) with `List.load`/`store` or `Bytes.load` + `.bitmask()` for vectorized scans and math, and `extern fn` / `extern type` / `@std/c.ms` (`c_str`, `c_memory`, `Ptr[T]`) for direct C ABI calls. Never wrap scalars in `Shared[T]` (`MSL163`). Integer-literal constant lists (`TABLE := [1, 2, 3]`) and strings are static zero-cost views; other constant lists/maps rebuild on every read. Start independent I/O promises before `.wait()` and stream large inputs (`lines(stream)`). Measure with `ms bench` or `--build-type Release`, never Debug.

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

fn tally(lines &List[String]) Map[String, Int] {
    var counts = Map[String, Int]()
    for line in lines {
        for word in line.split(" ") {
            if var n = counts[word]? {
                n += 1
            } else {
                counts[word.clone()] = 1
            }
        }
    }
    return counts
}

fn main() Void! {
    value := ok_or("42".parse_int(), Error("expected an integer"))?
    var counter = Counter()
    counter.add(value)
    relabel(counter, "total")
    counts := tally(["a b", "a"])
    print(f"{counter.name()}: {counter.value()} ({counts.get_or("a", 0)})")
}
```

## References (load on demand)

- **Start here**: [Idioms](references/idioms.md) (thirteen complete programs), [Standard calls](references/standard-calls.md) (exact prelude signatures), [Standard modules](references/standard-modules.md) (`@std/` export map).
- **Language**: [Program structure](references/program-structure.md), [Values and control](references/values-and-control.md), [Types and functions](references/types-and-functions.md), [Projects and packages](references/projects-and-packages.md).
- **Data & safety**: [Collections and pipelines](references/collections-and-pipelines.md), [Errors and optionals](references/errors-and-optionals.md), [Ownership and cleanup](references/ownership-and-cleanup.md).
- **Concurrency, SIMD & C ABI**: [Effects and concurrency](references/effects-and-concurrency.md), [Servers and state](references/servers-and-state.md), [SIMD and C ABI](references/simd-and-c-abi.md) (`Simd[T, N]`, `extern fn`/`extern type`, `@std/c.ms`).
- **Checking & verification**: [Validation](references/validation.md) (CLI workflow and wrong/right table), [Verification](references/verification.md) (`verify` blocks, `invariant`/`transition`, Lean 4 proofs).
