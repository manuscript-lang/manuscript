<div align="center">

# Manuscript

**The language for the agentic era.**

[Get started](documentation/learn/getting-started.md) · [Guide](documentation/guide/_index.md) · [Performance](bench/perf/README.md) · [Vision](VISION.md)

</div>

Agents write a great deal of the code in a project now. A person still has to understand it, decide that it is right, and ship it. The languages most of us know were built for a person at the keyboard who already knew which function to call. Manuscript is for the other arrangement. The language is small enough that an agent and a person can read the same source. The compiler answers in a sentence the agent can follow, and, when the repair is mechanical, hands back the edit. Every value has one owner, so a reader can see who holds a piece of data without a lifetime annotation and without a garbage collector.

It is statically typed, and it compiles to a native executable.

## A server, read straight through

This program listens on a free local port, answers one request, prints the body, and shuts the server down.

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

A function is `fn`. The types of the parameters come after their names, and the result type comes after that. `main` returns `Void!`, which means "nothing, or an error." `T!` is `Result[T, Error]`. The `?` on a call is how failure leaves the function: if `serve` cannot bind, `main` returns that error and the process exits with it. Success falls through to the next line.

`import` names the declarations the file actually uses, and the path is a file in the standard library that ships inside `ms`. You do not fetch a package to answer HTTP. `serve` on port zero asks the operating system for a free port, and `address()` tells you which one you got. `buffered` turns a function that builds a whole response into the handler the server expects. `text` is that response: a status and a body. `f"..."` interpolates the path. A plain quoted string does not interpolate at all.

`fetch(...).wait()` is the concurrency model. Work that waits returns a promise, and `wait` takes the result. You do not mark `main` as async, and you do not mark the functions it calls. `promise` itself starts work on a thread the runtime chooses. `wait_all` collects several results, in the order you started them. If you drop a promise that has not finished, its work is cancelled and the drop waits until that work stops.

A `pipe` carries a value from one owner to another when two pieces of work have to talk. On the server, each accepted connection is its own promise and stays on the thread that took it. By default the server uses every core.

`ms check --only types` on this file prints `Checked` and stops. It does not generate machine code. That is the step an agent can afford to run after every edit. `ms run` and `ms test` then build a Debug binary, with a light LLVM pipeline. `ms build` defaults to Release, which is what you ship. On 16 November 2026, revision `9f09fd55`, a generated project of 122,957 lines took 5.94 seconds for a cold Debug build on a 4-core Linux machine, and check plus lowering was 2.3 seconds of that. The cold Release build took 41.07 seconds. The command and the machine are in [bench/perf/compile-time/results.md](bench/perf/compile-time/results.md).

Records, enums, and generics are the same shape as this function. `type` names a record. `enum` names a tagged union, and `match` has to cover it. `List[Int]` and `fn id[T](value T) T` are ordinary types. An interface is a list of methods, and a type meets it by having those methods. There is no `any`. A JSON value is decoded into a record you declared, and the compiler rejects the call if that record cannot be decoded. A round trip of `{"name":"ada"}` through a record with a `name` and `enabled Bool = true` prints `{"name":"ada","enabled":true}`.

## What the compiler says back

An agent does not know your library the way a person who wrote it does. It arrives with spellings from other languages. Manuscript treats that as a normal edit, and the error names the replacement.

<!-- manuscript-example: {"mode":"error","contains":"unknown binding println"} -->
```manuscript
fn main() Void {
    println("hi")
}
```

```text
unknown.ms:2:5: resolution: unknown binding println; there is no println: use print(value), which writes any value and a newline; for write errors or bytes import stdout from "@std/io/io.ms" and call stdout().write("text\n")
```

The command exits 1. The agent does not have to remember that the function is `print`, and it does not have to pull a manual into its context to find out.

When the repair is mechanical, the message includes the edit. `:=` binds a name you will not assign again. `var` binds one you will. This program uses the wrong one:

<!-- manuscript-example: {"mode":"error","contains":"cannot assign immutable binding count"} -->
```manuscript
fn main() Void {
    count := 2
    count += 1
    print(count)
}
```

The message reads `cannot assign immutable binding count; declare it with 'var count = ...' instead of 'count := ...'`. Pass `--json` and that message is a record an editor or an agent can apply without parsing English: code `MS3060`, the bytes of `count :=`, and the replacement `var count =`. `ms check --only types count.ms --fix` applies it, prints `ms: applied 1 fix in 1 file`, and the file checks. `ms help MS3060` is the one-line description of that rule.

A mistake about meaning does not come back as an edit. If you use a value after it has moved, the compiler explains the move and leaves the source alone, because inserting `.clone()` would hide a decision. Looking up a name is bounded for the same reason the errors are short. `ms search read file` prints five signatures and stops. Asking for twenty matches still stops at ten. `ms search prelude.List` ends by telling you how many members it left out. The agent gets a page, not the library.

## One owner

Rust answers this with lifetimes in the source. Go answers it with a collector. Manuscript answers it by giving every value that is not a primitive one owner, and by checking each transfer.

Passing a value borrows it. The caller still has it when the function returns. The signature says `var` if the callee may change the argument, and `move` if the callee takes it. The call site does not repeat the word. You write `add_gift(cart)` either way, and the signature is what tells you which. `.clone()` is the copy, and it is written where the copy happens. Nothing copies a string, a record, or a list behind your back. `Int`, `Float`, `Bool`, and an enum that carries no payload copy by themselves.

If a function returns a view into an argument, the signature says `hold` on that argument and `&` before the result type: `fn hold Box.list() &List[Int]`. The owner cannot move or change while the view is alive. There is no lifetime parameter, because the borrow is not allowed to outlive the owner the checker is already tracking. A file or a socket opened in a scope closes when the scope ends, including when `?` returns early.

Here is the whole model on a cart of items. `summary` reads the cart. `add_gift` changes it. `archive` stores it, so the call passes a clone and the original remains.

<!-- manuscript-example: {"mode":"run","stdout":"Sam has 2 items\nSam has 3 items\nSam has 4 items; archived: 3\n"} -->
```manuscript
type Cart {
    owner String
    items List[String]
}

fn summary(cart Cart) String {
    return f"{cart.owner} has {cart.items.length()} items"
}

fn add_gift(var cart Cart) Void {
    cart.items.append("gift card")
}

fn archive(move cart Cart, var history List[Cart]) Void {
    history.append(cart)
}

fn main() Void {
    var cart = Cart("Sam", ["pen", "ink"])
    print(summary(cart))
    add_gift(cart)
    print(summary(cart))
    var history = List[Cart]()
    archive(cart.clone(), history)
    cart.items.append("notebook")
    print(f"{summary(cart)}; archived: {history[0].items.length()}")
}
```

```text
Sam has 2 items
Sam has 3 items
Sam has 4 items; archived: 3
```

Drop the `.clone()` and the compiler rejects the later use of `cart`. It names the line that gave the cart away and the line that tried to use it again. That is the check. A value was transferred, and the old name is dead.

Integer overflow is the same kind of fact. A constant expression that cannot fit in `Int` fails the check. An overflow that depends on a runtime value prints `Int overflow; the result does not fit in signed 64 bits` and the process exits 134. It is not an error you catch with `?`.

## What a function is allowed to touch

A function is pure unless a comment above it permits what it reaches. The comment is the whole feature. The language does not gain a keyword for it. `// ms: effect db.write` gives `save` a name, and its callers see that name rather than the file write hidden in the body. `audit` calls `save` and never allows `db.write`, so the lint draws the chain:

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
import write_file from "@std/os/fs.ms"

// ms: effect db.write
// ms: allow_effect std.fs.write
fn save(order String) Void! {
    return write_file("orders.log", order).wait()
}

fn audit(total Int) Void! {
    return save(f"audit {total}")
}

fn main() Void {
    return
}
```

```text
effect.ms:10:12: warning MSL116: `audit` reaches db.write: audit -> save; permit it with `// ms: allow_effect db.write`, move the call to the caller, or take a capability parameter
```

The warning does not fail the build unless you pass `--deny-warnings`. `main`, `test`, and `fixture` are the edge of the program, so they are not checked. This is a compile-time reading of the call graph. The running program does not refuse the call.

`export` is the other line a reader looks for. It is what another module is allowed to call. `ms map` draws the checked program, as calls, effects, errors, or ownership, and `ms map --format html` writes that drawing to one file you can open offline. Given a diff, `ms map --view review --diff` ranks changes to exported signatures and effects a function newly reaches. It does not run the tests. An edit that stays inside a function body can still change the behavior.

## Around the language

The same `ms` binary formats, tests, benchmarks, builds, and profiles. Linking uses the `lld` shipped with that build, so the machine that compiles a program does not need a C compiler.

Tests are `test` blocks next to the code. A property test draws values and shrinks a failure down to a small case. `ms test --fuzz 2s` keeps drawing until the time is spent. On the test below it printed the seed it started from, and then `1 tests, 0 failed`. The drawing is random and the shrinking is systematic. It does not watch which branches ran.

<!-- manuscript-example: {"mode":"test"} -->
```manuscript
import expect_equal from "@std/test/test.ms"
import check, ints, lists from "@std/test/property.ms"

test "reverse twice" {
    check("reverse twice", lists(ints(-5, 5)), xs => expect_equal(xs.reversed().reversed(), xs))?
}
```

`ms bench` times a block and counts the allocations inside it. `ms run --profile` writes folded stacks, a pprof profile, and a short text report. A program that only prints a line produces no samples, and the tool says to run it longer. Release builds keep frame pointers and DWARF line tables, so the profile can name your function rather than an address.

`ms fmt` has one style and no configuration file. `ms init` writes a project: `ms.toml`, a `main`, a test, and the git rules that keep the build cache out of the repository. `ms build program.ms -o program` writes a native executable. `ms build --emit mir` prints the lowered program instead of linking it, which is the view you want when the question is what the compiler did.

Dependencies are git repositories. `ms add` records the commit and a hash of the contents in `ms.lock`, and a later build fails if the bytes differ. `ms lsp` is the language server. The extension under `extensions/vscode` starts it.

The standard library is compiled into `ms`, which is why the server above did not fetch anything. Beside HTTP it reads and writes files, runs processes, and packs archives. It decodes JSON, YAML, TOML, CSV, XML, and HTML into types you declare. It speaks WebSockets and server-sent events. TLS is how a listener leaves plain HTTP/1.1 and negotiates HTTP/2. The crypto is the usual set: SHA-2 and SHA-3, HMAC, AES-GCM, Ed25519, and elliptic-curve and RSA operations. Images cover PNG, JPEG, BMP, and PPM. Numbers go out to decimals and big integers. There is a regular-expression engine, a logger, command-line parsing, and `retry` with a delay that will not grow without a cap.

## How fast the code is

There is no garbage collector in the run time. Scope end frees what the scope still owns, which is why the ownership rules above are also the performance story. The generated code comes from LLVM.

On 14 November 2026, revision `d4006e73`, a machine with 4 vCPUs ran the suite and kept the minimum of five runs. Of the 21 programs with a Rust version, Manuscript was faster on 11 and within 1.1× on four more. Three were not close. Appending to a string in a loop took 43.9× as long as Rust. A crowd of tiny tasks took 3.2×. Walking a directory of small files took 3.6×. Against the C versions in that table, Manuscript was faster on sorting records, summing JSON, and deduplicating lines, about level on a word count and a report, and slower where the work is walking files: `treegrep` took 94 ms against C's 28 ms. A ratio below one means Manuscript was faster. The table is [bench/perf/results.md](bench/perf/results.md). The way a run is built is [bench/perf/README.md](bench/perf/README.md). Later notes on that page change single programs. They do not replace the table.

A parked task is cheap in memory, separately from those timings. On 4 November 2026, revision `1e1b2d4a`, the same shape of machine measured a sleeping task at 5.0 KB resident while parked and 3.8 KB after idle stacks were hibernated, both at 100,000 tasks and at 1,000,000. [bench/perf/tasks/README.md](bench/perf/tasks/README.md).

## Not built

A few things the design does not do are easy to assume from the words above. Effects are not enforced again while the program runs. There are no design-by-contract assertions. In a review report, "contract" means an exported signature or its visibility changed. There is no mutation testing, and nothing seals the compiler against tampering. `ms test --fuzz` does not steer by coverage. Building this compiler with the address and undefined-behavior sanitizers is a CMake preset named `sanitize`. Your program does not take that flag.

## Status

Manuscript is in beta. This tree is 2026.11.0, which is what `ms --version` prints. From that version the syntax, records, enums, `match`, optional values, results, `?`, the one-owner rules, `promise` and `wait`, imports, the keys of `ms.toml`, the shape of `--json`, and the diagnostic code numbers are frozen. Other standard-library names can still change, and so can packages. The list is [what is frozen](documentation/core-language/stability.md).

Release builds cover Linux, macOS, and Windows, on amd64 and arm64. Everything run for this page was run on Linux amd64. The license is MIT.

Until a release is published, build from source. You need clang, CMake 3.25 or newer, and Ninja.

```sh
cmake --preset ci
cmake --build --preset ci
cmake --build --preset ci --target llvm-lib
```

`ms` is `.artifacts/build/ci/src/cli/ms`. `make build` does the same thing. The linker is `.artifacts/build/ci/lld/ld.lld`. Set `MS_LLD` to that path when `lld` is not on your `PATH`.

The install scripts download a GitHub release. On 29 November 2026 those URLs returned 404. The release page itself returned 200. When tag `v2026.11.0` is published, matching `.msversion`, the scripts expect `manuscript-linux-amd64.tar.gz`, `manuscript-linux-arm64.tar.gz`, `manuscript-darwin-amd64.tar.gz`, `manuscript-darwin-arm64.tar.gz`, `manuscript-windows-amd64.zip`, and `manuscript-windows-arm64.zip`, each with a `.sha256` beside it, and `manuscript-skill.tar.gz` with its `.sha256`.

```sh
curl -fsSL https://manuscript-lang.github.io/manuscript/install.sh | sh
```

```powershell
irm https://manuscript-lang.github.io/manuscript/install.ps1 | iex
```

`MS_VERSION=2026.11.0` selects that tag. With no version set, the script follows `releases/latest`.

## Questions people ask

**Why not Rust, Go, or Zig?**

Rust is the right choice when you want lifetimes in the source and the ecosystem around them. Go is the right choice when you want a collector and the libraries that come with one. Zig is the right choice when you want allocators and a C toolchain. Manuscript is for a constraint those three do not take as the starting point. An agent will write most of the program, and a person has to audit it. The memory rules are the section above. The compiler's errors are written so a program can apply them. What you give up is maturity. The library is the one in this repository. A dependency is a git repository pinned by commit and by a hash of its bytes, and packages are not frozen.

**How is the memory safe?**

One owner for each value that is not a primitive. A call borrows, unless the signature says `move` or `var`. A copy is `.clone()`, at the call. A view is `hold` on the argument and `&` on the result, and the owner stays where it is while the view lives. Use after a move is a compile error. Scope end frees what is still owned there. There is no lifetime annotation because the borrow is not allowed to escape the owner.

**What should an agent actually run?**

`ms check --only types` after an edit. `--json` when it needs the diagnostic as data, and `--fix` when the diagnostic carries a replacement. `ms search` when it needs a signature. The wrong-name error and the `var` repair above are the shape of that loop. This repository does not publish a comparison of how often agents finish tasks in Manuscript and in other languages.

**Where do I start?**

Build `ms`, run `ms init hello`, then `ms run hello`. The [guide](documentation/guide/_index.md) is the next hour. The [vision](VISION.md) is where the project is going.
