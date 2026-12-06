# Manuscript

**Simple like Go. Safe and fast like Rust.**

A compiled language for code written by agents. No GC, no lifetimes, no `async`, one tool.

[Docs](https://manuscript-lang.github.io/manuscript/) · [Get started](documentation/learn/getting-started.md) · [Why Manuscript](documentation/learn/why-manuscript.md) · [Benchmarks](bench/perf/results.md) · [Vision](VISION.md)

<!-- manuscript-example: {"mode":"run","stdout":"hello /orders\n"} -->
```manuscript
import (
    fetch from "@std/net/fetch.ms",
    buffered, text from "@std/net/http.ms",
    serve from "@std/net/net.ms",
)

fn main() Void! {
    handler := buffered(request => text(200, f"hello {request.path}"))
    server := serve("127.0.0.1:0", handler)?
    response := fetch(f"http://{server.address()}/orders").wait()?
    print(response.text()?)
    return server.close()
}
```

```text
hello /orders
```

## Ownership without GC or lifetimes

- **One owner per value, no refcounting, no GC.** Parameters borrow by default, `.clone()` is the only copy, scalars copy, and `var` marks exclusive mutation. Returning a borrowed part marks the source with `hold` and `&` instead of named lifetime parameters.
- **Use-after-move is a compile error** naming both lines.
- **Deterministic cleanup.** Any `Closeable` closes on every exit: `return`, `?`, a fault, or cancellation.
- **Checked arithmetic and isolated faults.** Integer overflow traps instead of wrapping. A fault inside a `promise` ends only that promise (`wait` returns `EIO` and the fault report); the process keeps running.

<!-- manuscript-example: {"mode":"error","contains":"is moved here but used again"} -->
```manuscript
fn main() Void {
    name := "ada"
    var names = List[String]()
    names.append(name)
    print(name)
}
```

```text
move.ms:4:18: type: `name` is moved here but used again at 5:11; a value has one owner, so move it only at its last use, or pass `name.clone()` if the original is still needed
   |
 4 |     names.append(name)
   |                  ^
1 error; fix them and re-run
```

## Fast to compile, fast to run

- **Written in C** with one shared MIR and two in-process backends: **Cranelift** for Debug, **LLVM** for Release.
- **A 498k-line project checks in 4.3 s**; a cold Cranelift Debug build, binary included, takes **19.6 s** and a cold LLVM Release build **100 s**. Go's cold build of the same program takes 28.4 s ([measured](bench/perf/compile-time/results.md#2026-11-30-500k-lines-cold-builds)).
- **MIR optimization passes** before codegen: in-place string append, zero-allocation `split` loops, inlined map lookups, specialized sorts, and register-promotable stack slots.
- **0.90× Rust's runtime** (geometric mean across [21 whole-program benchmarks](bench/perf/results.md)), **0.43× Go** across 23, **1.06× C (`gcc -O2`)** across 10. Lower is better: 0.90× means 10% less time than Rust.
- **Standalone native binaries**: glibc 2.28 floor on Linux (`libc` + `libm`), or `--static` for static musl.

## Concurrency without colored functions

- **`promise(() => ...)` and `.wait()`**: ordinary functions, no `async`/`await`.
- **One work-stealing thread per core** (63 max); **~5 KB per parked task** with idle stack hibernation ([measured](bench/perf/tasks/README.md)).
- **No data races**: promise lambdas borrow captures read-only; values cross threads over typed `pipe`s.
- **Structured cancellation**: dropping a promise or losing an HTTP client cancels its work and closes its resources.

<!-- manuscript-example: {"mode":"run","stdout":"[one, two]\n"} -->
```manuscript
import promise, wait_all from "@std/concurrency/promise.ms"

fn main() Void! {
    first := promise(() => ok("one"))
    second := promise(() => ok("two"))
    print(wait_all([first, second])?)
}
```

```text
[one, two]
```

## Built for agents and review

The language, diagnostics and tools are tuned against how coding agents actually use them; on the [agent benchmark](bench/agent/), agents pass tasks in Manuscript at the same rate as in Go, Rust and TypeScript.

- **No `any`, no runtime reflection.** Every type is statically visible; `@std/data/json.ms` generates typed codecs per type at compile time.
- **Actionable diagnostics (`<cause>; <fix>`)**: catches typos and habits from other languages, emits `--json`, and applies mechanical repairs with `ms check --only types --fix` and `ms check --only lint --fix`.
- **Bounded API lookup**: `ms search` returns only matching signatures, not a full manual.
- **Comment-based effects**: mark `// ms: effect db.write` once; `ms check --only lint` flags every unapproved caller with its call chain. Git dependencies declare their allowed effects in `ms.toml` and fail the build if a newer version requests more.
- **Visual and ranked review**: `ms map --format html` emits one offline HTML explorer (source, types, calls, ownership, `--diff` overlay); `ms map --view review --diff` ranks changed contracts, error flow, effects, and resource scopes.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="website/static/images/code-map-review-dark.png">
  <img alt="A change review in the code map: place_order can now print, with its edited lines inline, the callers that gain the effect, and the review queue on the left" src="website/static/images/code-map-review.png">
</picture>

<!-- manuscript-example: {"mode":"error","contains":"did you mean 'print'?"} -->
```manuscript
fn main() Void {
    prnt("hi")
}
```

```text
typo.ms:2:5: resolution: unknown binding prnt; did you mean 'print'?
   |
 2 |     prnt("hi")
   |     ^
1 error; fix them and re-run
```

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
import write_file from "@std/os/fs.ms"

// ms: effect db.write
// ms: allow_effect std.fs.write
fn save(order String) Void! {
    return write_file("orders.log", order).wait()
}
fn audit(total Int) Void! {
    return save(f"{total}")
}
```

```text
effect.ms:9:12: warning MSL116: `audit` reaches db.write: audit -> save; permit it with `// ms: allow_effect db.write`, move the call to the caller, or take a capability parameter
   |
 9 |     return save(f"{total}")
   |            ^
1 warning; warnings do not fail ms check --only lint; pass --deny-warnings to fail on them
```

## One tool, batteries included

- **Toolchain**: `ms check` · `ms fmt` · `ms test` (property tests & `--fuzz`) · `ms bench` · `ms run --profile` (source-attributed pprof & folded stacks) · `ms map` · `ms search` · `ms lsp` · `ms build`
- **Standard library**: HTTP/1.1, HTTP/2, WebSockets, TLS · typed JSON plus YAML, TOML, CSV, XML · crypto · regex · big integers & decimals · PNG/JPEG images · files, processes, git-pinned packages

## Get started

```sh
curl -fsSL https://manuscript-lang.github.io/manuscript/install.sh | sh
ms init hello && ms run hello
```

```powershell
irm https://manuscript-lang.github.io/manuscript/install.ps1 | iex
```

Other ways to install:

```sh
brew tap manuscript-lang/manuscript https://github.com/manuscript-lang/manuscript && brew install manuscript  # Homebrew
docker run --rm ghcr.io/manuscript-lang/manuscript --version  # Docker image
```

```yaml
- uses: manuscript-lang/manuscript/.github/actions/setup-manuscript@2026.12.0  # GitHub Actions
```

Agent skill (installs standalone, no compiler required):

```sh
curl -fsSL https://manuscript-lang.github.io/manuscript/install-skill.sh | sh
```

[Build from source](documentation/contributing/development.md).

## Status

Beta 2026.11.0, [core language frozen](documentation/core-language/stability.md). Linux, macOS, Windows (amd64 & arm64). MIT.
