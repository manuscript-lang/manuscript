# Manuscript

**Simple like Go. Safe and fast like Rust.**

A compiled language for code written by agents. No GC, no lifetimes, no `async`, one tool for everything.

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

## Fast

- **Fast checks.** Check and lowering of a 123k-line project took 2.3 s, one phase of a timed Debug build ([bench/perf/compile-time/results.md](bench/perf/compile-time/results.md), 2026-11-16).
- **Cranelift debug builds.** A cold Debug build of that project took 5.94 s, including Cranelift codegen and link.
- **LLVM release builds.** Native, optimized code.
- **No garbage collector.** Memory is freed when its owner goes out of scope.
- **One MIR, two backends.** Source lowers to MIR. Passes there append a string in place, keep a `split` that never escapes off the heap, inline map probes, and generate a sort for a known comparator. Debug emits Cranelift when that library is present, otherwise LLVM. Release emits LLVM.

**0.90× Rust's runtime** on average across [21 benchmarks](bench/perf/results.md).

## Safe

- **Use-after-move is a compile error** that names both lines.
- **A `Closeable` closes on every exit** from its scope: `return`, `?`, a fault, or cancellation.
- **Integer overflow stops the program** instead of wrapping.
- **A fault inside a promise ends that promise.** `wait` returns `EIO` and the fault report. The process keeps running.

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

## Built for agents

- **Errors say exactly what to change:** `prnt` → *did you mean 'print'?*
- **Machine-readable fixes** in `--json`; `ms check --fix` applies them.
- **`ms search`** returns a few signatures, not the whole library.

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

## Concurrency

- **`promise` and `.wait()`**, no colored functions.
- **The scheduler uses one thread per core,** 63 at most.
- **Dropping a promise cancels it,** so does a client disconnecting.
- **~5 KB per parked task.**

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

## Understand code you didn't write

- **Mark effects** with `// ms: effect db.write`; every unapproved path to it gets flagged.
- **`ms map`** draws calls and ownership as one HTML page.
- **`ms map --view review --diff`** surfaces API changes and new effects.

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

## One tool

`ms fmt` · `ms test` (property tests, fuzzing) · `ms bench` · `ms run --profile` · `ms lsp`

## Batteries included

HTTP, TLS, WebSockets · JSON, YAML, TOML, CSV, XML into your types · crypto · regex · big decimals · images

## Get started

```sh
curl -fsSL https://manuscript-lang.github.io/manuscript/install.sh | sh
ms init hello && ms run hello
```

```powershell
irm https://manuscript-lang.github.io/manuscript/install.ps1 | iex
```

[Build from source](documentation/contributing/development.md).

## Status

Beta 2026.11.0, [core language frozen](documentation/core-language/stability.md). Linux, macOS, Windows. MIT.
