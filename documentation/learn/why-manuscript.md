+++
title = "Why Manuscript"
weight = 6
description = "Simple like Go. Safe and fast like Rust. Single ownership without GC or lifetimes, color-free promises, Cranelift/LLVM native speed, and static review tools."
+++

# Why Manuscript

**Simple like Go. Safe and fast like Rust.** A compiled language for code written by agents.

Coding agents now write a growing share of production code, while people still own, debug, and ship it. Manuscript is built for that split: a small, explicit language with single-owner memory, color-free concurrency, native speed, and static review tools in one toolchain.

## Small core, no `any`, no reflection

Every value has a static type visible to the compiler and analysis tools: `Int`, `String`, `List[T]`, `Map[K, V]`, nominal `type` records, tagged `enum`s, interfaces, generics, optionals (`T?`), and error results (`T!`). There is no `any` escape hatch and no runtime reflection; JSON, YAML, TOML, CSV, and XML codecs are generated per type at compile time.

<!-- manuscript-example: {"mode":"run","stdout":"1650 cents\n"} -->
```manuscript {filename="shop.ms"}
enum Item {
    Book(pages Int)
    Coffee(grams Int)
}

interface Priced {
    fn cents() Int
}

fn Item.cents() Int {
    match self {
        Book(pages) => return 500 + pages * 2
        Coffee(grams) => return grams * 3
    }
}

fn sum_by[T](items List[T], price fn(T) Int) Int {
    var total = 0
    for item in items {
        total += price(item)
    }
    return total
}

fn main() Void {
    cart := [Item.Book(pages: 200), Item.Coffee(grams: 250)]
    total := sum_by(cart, item => item.cents())
    print(f"{total} cents")
}
```

```text
1650 cents
```

Plain keywords (`and`, `or`, `not`, `fn`, `var`, `else if`, `null`) keep syntax regular and economical in context.

## Ownership without GC or lifetime annotations

- **One owner per value, no refcounting, no GC.** Parameters borrow by default; `move`, returning, or storing transfers ownership; `.clone()` is the only copy; scalars copy; `var` marks exclusive mutation. Returning a borrowed part marks the source with `hold` and `&` — no named lifetime parameters.
- **Compile-time move checks.** Reading a value after it moved fails with both source locations.
- **Deterministic resource cleanup.** Any `Closeable` closes on every scope exit: `return`, `?`, a fault, or cancellation.
- **Checked arithmetic and isolated faults.** Integer overflow traps instead of wrapping. A fault inside a `promise` ends only that promise (`wait` returns `EIO` and the fault report); the process stays alive.

See [ownership and references](../core-language/types/references.md) and [managing resources](../core-language/cleanup/_index.md).

## Concurrency without colored functions

Wrap any call in `promise(() => ...)` and collect it with `.wait()` or `wait_all(...)`. There is no `async` or `await`, so ordinary functions work everywhere.

- **One work-stealing thread per core** (capped at 63).
- **~5 KB per parked task** on Linux with idle stack hibernation ([measured](https://github.com/manuscript-lang/manuscript/blob/main/bench/perf/tasks/README.md)).
- **Data-race freedom by construction.** Promise lambdas borrow captures read-only; values move across threads over typed `pipe`s.
- **Structured cancellation.** Dropping a promise or losing an HTTP client cancels its work and runs cleanup.

See [concurrency](../core-language/concurrency/_index.md).

## One MIR, two backends, native speed

The compiler is written in C and lowers every program through one shared intermediate representation:

```text
Manuscript source -> HIR -> MIR -> Cranelift (Debug) | LLVM (Release)
```

- **Fast edit loop.** On a generated 123k-line project (1,001 files, ~12k functions, 4 cores), check and lowering take **2.3 s** and a cold Cranelift Debug build, binary included, takes **5.9 s** ([compile-time results](https://github.com/manuscript-lang/manuscript/blob/main/bench/perf/compile-time/results.md)).
- **MIR passes before codegen.** In-place string append, zero-allocation `split` loops, inlined map probes, specialized sorts, and register-promotable stack slots run once before backend emission.
- **Native runtime speed.** Release builds emit LLVM code averaging **0.90× Rust** across 21 whole-program benchmarks, **0.43× Go** across 23, and **1.06× C (`gcc -O2`)** across 10, with every run's output verified ([full results](https://github.com/manuscript-lang/manuscript/blob/main/bench/perf/results.md), including where Manuscript is slower).
- **Standalone executables.** Linux builds link only `libc` and `libm` (glibc 2.28 floor), or `--static` produces a self-contained musl binary.

## Built for the agent loop and human review

- **Diagnostics that name the fix.** Every diagnostic reads `<cause>; <fix>`, translates habits from other languages (`len()`, `&&`, `none`, `println`), emits structured `--json`, and applies mechanical fixes via `ms check --only types --fix` and `ms check --only lint --fix`.
- **Bounded API discovery.** `ms search` returns only the matching declarations instead of loading a full manual into context.
- **Comment-based effects.** Mark `// ms: effect db.write` once; `ms check --only lint` flags every unapproved caller with the call chain (`audit -> save`) and adds no language syntax. Git dependencies are pinned by commit and content hash, run no install scripts, and declare their allowed effects in `ms.toml`.
- **Visual and ranked review.** `ms map ms.toml --format html` generates one offline HTML explorer with source, checked types, calls, ownership, and a `--diff` overlay. `ms map --view review --diff` ranks changed contracts, error flow, effects, and resource scopes.
- **Measure in one toolchain.** `ms test` (with property tests and `--fuzz`), `ms bench`, and `ms run --profile` (source-attributed pprof and folded stacks) ship in the same `ms` tool.

On the same hidden-test challenges, frontier agents write passing Manuscript programs at the same rate as Go, Rust, and TypeScript. See [working with an agent](../guide/working-with-an-agent.md).

## Status

Beta `2026.11.0`, [core language frozen](../core-language/stability.md). Linux, macOS, and Windows (amd64 & arm64), MIT license. See the [vision](https://github.com/manuscript-lang/manuscript/blob/main/VISION.md) for long-term direction.

**Next:** [Run your first program](getting-started.md)
