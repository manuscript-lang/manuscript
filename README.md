<div align="center">

# Manuscript

**The language for the agentic era.**

[Get started](documentation/learn/getting-started.md) · [Guide](documentation/guide/_index.md) · [Performance](bench/perf/README.md) · [Vision](VISION.md)

</div>

Manuscript is a statically typed language that compiles to a native executable, with one owner per value and no garbage collector. It exists so an agent and a person share one `ms` binary: the agent gets a diagnostic it can apply, and the person can see who owns a value and which effects a function reaches.

<!-- manuscript-example: {"mode":"run","stdout":"{\"name\":\"ada\",\"enabled\":true}\n"} -->
```manuscript
import parse, stringify, StringifyOptions from "@std/data/json.ms"

type Config {
    name String
    enabled Bool = true
}

fn roundtrip(text String) Result[String, Error] {
    config := parse[Config](text)?
    return stringify(config, StringifyOptions(strict: true))
}

fn main() Void! {
    print(roundtrip("{\"name\":\"ada\"}")?)
}
```

```text
{"name":"ada","enabled":true}
```

`parse[Config]` is rejected at compile time unless `Config` is `Data`. There is no reflection API. The run above is `ms run` on this tree (`Manuscript 2026.11.0`).

On the [2026-11-14 suite](bench/perf/results.md) (revision `d4006e73`, 4 vCPU, minimum of 5 runs), Manuscript was faster than Rust on 11 of 21 programs and within 1.1× on 4 more. The slow outliers on that run were string append (`concat`, 43.9× Rust), many tiny tasks (`workers`, 3.2×), and a directory walk (`treegrep`, 3.6×). Method and later runs: [bench/perf/README.md](bench/perf/README.md).

## Fast feedback

`ms check` typechecks, and stops before LLVM. `ms run` and `ms test` default to a Debug build (a light LLVM pipeline). `ms build` defaults to Release.

A generated 122,957-line project (1,001 files, about 12,000 functions), 4 cores, Linux, one run, 2026-11-16, revision `9f09fd55`: cold Debug 5.94 s, of which check and lower was 2.3 s; cold Release 41.07 s. Differences under half a second are noise on that page. [bench/perf/compile-time/results.md](bench/perf/compile-time/results.md).

## A compiler an agent can apply

An unknown name fails the check and names the spelling to use. `ms check --only types` exits 1:

<!-- manuscript-example: {"mode":"error","contains":"unknown binding println"} -->
```manuscript
fn main() Void {
    println("hi")
}
```

```text
unknown.ms:2:5: resolution: unknown binding println; there is no println: use print(value), which writes any value and a newline; for write errors or bytes import stdout from "@std/io/io.ms" and call stdout().write("text\n")
```

When the repair is mechanical, `--json` carries a byte range and a replacement. For `count := 2` followed by `count += 1`, the diagnostic is `MS3060` and `"replacement": "var count ="`. `ms check --only types count.ms --fix` prints `ms: applied 1 fix in 1 file` and the file typechecks. An ownership error has no `fix` field. `ms help MS3060` prints the mutation repair.

`ms search` returns 5 matches by default and at most 10. `ms search read file` (run outside this repository) stopped at five standard-library signatures. `ms search parse --limit 20` inside this repository still printed 10 matches and `+434 more project matches`. A declaration page stops on its own (`ms search prelude.List` ended with `... 12 more`). Output past 3,500 bytes is cut; these queries did not hit that cut. The caps are `DEFAULT_LIMIT`, `MAX_LIMIT`, and `OUTPUT_BUDGET` in `src/cli/search_symbol_command.c`.

## Small enough to read

A program is functions, `type` records, `enum`s, and interfaces. `T?` is a missing value. `T!` is `Result[T, Error]`. `?` returns the error. `f"..."` interpolates. `"..."` does not. Blocks are braces. The sample at the top is the whole pattern: import what you call, name the types, and let `?` leave on failure.

## Where the program reaches

A value has one owner. The last use moves it. `.clone()` is the copy. This is a compile error:

<!-- manuscript-example: {"mode":"error","contains":"is moved here"} -->
```manuscript
fn main() Void {
    var names = List[String]()
    first := "ada"
    names.append(first)
    print(first)
}
```

```text
own.ms:4:18: type: `first` is moved here but used again at 5:11; a value has one owner, so move it only at its last use, or pass `first.clone()` if the original is still needed
```

Effects are comments. A function is pure unless a comment permits what it reaches. `ms check --only lint` warns and names the call chain. It does not enforce anything at run time. `main`, `test`, and `fixture` are not checked. A warning does not fail the command unless you pass `--deny-warnings`.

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

That command exited 0.

`ms map hello.ms` prints the checked call graph (`main` to `print` for a one-line program). `--format html` writes one offline file (76,676 bytes for that program). Other views, from `ms help map`: overview, effects, errors, modules, flow, scope, tasks, types, ownership, inspect.

`ms map --view review --diff` ranks exported signature changes and newly reached effects. It does not run tests. A body edit can still change what the program does.

## Concurrency without async

There is no `async` and no `await`. `promise` starts the work. `wait` takes the result. The closure borrows what it captures.

<!-- manuscript-example: {"mode":"run","stdout":"4\n"} -->
```manuscript
import promise from "@std/concurrency/promise.ms"

fn main() Void! {
    value := promise(() => ok(2 + 2)).wait()?
    print(value)
}
```

```text
4
```

`wait_all`, `wait_first`, and `cancel_switch` are in the same module. Dropping an unfinished promise cancels it and waits (`src/stdlib/concurrency/promise.ms`). `pipe` is in `@std/io/io.ms`. Those three were not run for this file. A parked sleep task was 5.0 KB resident, and 3.8 KB after idle hibernation, at 100,000 and at 1,000,000 tasks (Linux, 4 vCPUs, 2026-11-04, revision `1e1b2d4a`, [bench/perf/tasks/README.md](bench/perf/tasks/README.md)).

An HTTP listener without `TlsOptions` serves HTTP/1.1. With `TlsOptions` it serves HTTPS and negotiates HTTP/2 or HTTP/1.1 (`src/stdlib/net/http.ms`). The `cores` option defaults to every core. A small `serve` program typechecks; it was not started here.

## The toolchain

`ms --help` lists `check`, `fmt`, `build`, `run`, `test`, `bench`, `map`, `init`, `add`, `install`, `remove`, `search`, `lsp`, `help`, and `dev`. Linking uses the bundled `lld`. A user program does not need a C compiler.

- `ms test` on a property test printed `1 tests, 0 failed`. `ms test --fuzz 2s` printed `fuzzing property 'reverse twice' from seed 6109998425865410677` and then the same summary. That is a time budget and a shrinker, not a coverage-guided fuzzer.
- `ms bench` prints a median and allocation counts (`0 allocs` on a constant loop). Speed numbers belong to [bench/perf](bench/perf/README.md), not to that loop.
- `ms run --profile` writes `profile.folded`, `profile.pb`, `top.txt`, and the binary. A one-line program produced 0 samples and the tool said so. Builds keep frame pointers and DWARF line tables.
- `ms build hello.ms -o hello-bin` printed `Built hello-bin`. The binary printed `ready`. `ms build --emit mir` printed the lowered `fn @main`.
- `ms init` writes `ms.toml`, `src/main.ms`, `test.ms`, `.gitignore`, and `.gitattributes`.
- `ms fmt` rewrites source in place. `ms check` also fails when formatting has drifted.

## Standard library

Shipped in `src/stdlib/`, compiled into `ms`. The program at the top is `@std/data/json.ms`. The same tree includes YAML, TOML, CSV, XML, and HTML; SHA-2, SHA-3, HMAC, AES-GCM, Ed25519, ECDSA, ECDH, and RSA (`src/stdlib/crypto/crypto.ms`); PNG, JPEG, BMP, and PPM; files, processes, archives, HTTP, TLS, WebSocket, and server-sent events; `log`, CLI parsing, decimal and big integers, regex, and `retry`.

## Native speed, one owner

There is no garbage collector. Scope end frees what the scope still owns. The marks you write are:

| Spelling | What it does |
| --- | --- |
| `var` | Mutation. A keyword. On a binding, an exclusive borrow. On a parameter, the callee may change the argument. The call site still writes `f(a)`. |
| `move` | The parameter takes the value. Not a general keyword. The call site does not write it. |
| `hold` | The result keeps using this argument. Paired with `&` on the result. |
| `&` | A borrowed result (`fn hold Box.list() &List[Int]`) or a field that points at another owner. |
| `.clone()` | The only copy. A method. |

Borrowing is the default and has no spelling. `Int`, `Float`, `Bool`, and enums without payloads copy by themselves. There are no lifetime parameters. A constant that always overflows `Int` is a type error. A computed overflow prints `Int overflow; the result does not fit in signed 64 bits` and exits 134.

The speed claim is the suite linked above, not a blanket. On that 2026-11-14 run, against the C programs that were in the table, Manuscript was faster on `sortrecords`, `jsonsum`, and `dedupe`, about level on `wordfreq` and `report`, and slower on the file walks (`treegrep` 94 ms against C 28 ms). Quote a figure only from the dated page that recorded it. Later sections on that page change individual programs. They do not replace the 21-program table.

## Also

- `ms lsp` is the language server. `extensions/vscode` starts it. Not launched for this file.
- `ms add` and `ms install` pin a git dependency by commit and content hash in `ms.lock`. Not run here.
- Linux links glibc 2.28 or newer. `--static` links musl. `--static` was not run here.
- `--build-type` is `Debug`, `Release`, or `MinSizeRel`. Release keeps symbols. MinSizeRel strips them.
- `ms check --watch` rechecks on save. `ms run --json` reports a fault as data.
- Opening a file and reading one chunk printed `true`. The binding closes when the scope ends, including through `?`.

## Not in this release

Not implemented: design-by-contract assertions, runtime enforcement of effects, mutation testing, tamper locks, a coverage-guided fuzzer, and a sanitizer flag on your program. The review report's CONTRACT row is an exported signature or a visibility change. The `sanitize` CMake preset builds this compiler with ASan and UBSan. It is not an `ms` option.

## Install

Build from source. That is the path that works today. You need clang, CMake 3.25 or newer, and Ninja.

```sh
cmake --preset ci
cmake --build --preset ci
cmake --build --preset ci --target llvm-lib
```

`ms` is `.artifacts/build/ci/src/cli/ms`. `make build` does the same build and fetches LLVM. Linking uses `.artifacts/build/ci/lld/ld.lld`. If `lld` is not on `PATH`, set `MS_LLD` to that file. This machine needed that.

The install scripts download a GitHub release. They 404 until a release exists. On 2026-11-29 both `releases/latest/download/manuscript-linux-amd64.tar.gz` and `releases/download/v2026.11.0/manuscript-linux-amd64.tar.gz` returned HTTP 404. The release page itself returned 200. After tag `v2026.11.0` is published (it must match `.msversion`), the scripts request `manuscript-{linux,darwin}-{amd64,arm64}.tar.gz`, `manuscript-windows-{amd64,arm64}.zip`, each with a `.sha256`, plus `manuscript-skill.tar.gz` and its `.sha256`.

```sh
curl -fsSL https://manuscript-lang.github.io/manuscript/install.sh | sh
```

```powershell
irm https://manuscript-lang.github.io/manuscript/install.ps1 | iex
```

`MS_VERSION=2026.11.0` selects that tag. The default is `releases/latest`. `ms --version` on this build prints `Manuscript 2026.11.0`.

## FAQ

**Why a new language, instead of Rust, Go, or Zig?**
Rust makes lifetimes part of the source. Go collects garbage. Zig asks you to pass allocators. Manuscript checks a single owner: a use after a move is an error, and the spellings in the table above are the whole memory surface. The trade is a beta library and a smaller ecosystem. Packages are git repositories pinned in `ms.lock`, and that mechanism is not frozen. On the 2026-11-14 suite, some programs are slower than Rust and C. Those rows are in the table, not hidden.

**How is memory safe without a garbage collector or lifetime annotations?**
Every non-primitive value has one owner. Borrowing is the default, so a call reads the value in place. The checker rejects a use after the move. Scope end frees what is still owned there. The compiler does not accept a lifetime parameter because the language has none. This is a check on the source, not a proof I re-derived for this file. The move error above is the check running.

**What do agents actually get?**
A failing check that names the replacement (`println` to `print`), a `fix` field when the edit is mechanical, and `ms check --only types --fix` to apply it. `ms search` stops after a handful of signatures instead of dumping the library. Effects and ownership failures are separate diagnostics, so a wrong API and a moved value do not look like the same error. This repository does not publish a result that agents pass tasks as often in Manuscript as in another language.

**How mature is it? Where does it run? What is the license?**
Beta. From 2026.11.0 the frozen list is the syntax, `:=` and `var`, records, enums, `match`, `Optional`, `Result`, `?`, the one-owner rules, `promise` and `wait`, imports, `ms.toml` keys, `--json` shapes, and diagnostic code numbers. Other standard-library names can still change. [what is frozen](documentation/core-language/stability.md). Release builds are Linux, macOS, and Windows, each on amd64 and arm64 (`.github/workflows/dist.yml`). The commands in this file were run on Linux amd64. The license is MIT (`LICENSE`).
