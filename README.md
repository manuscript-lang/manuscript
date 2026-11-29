<div align="center">

# Manuscript

**Read the part of the diff that can change what the program does.**

[Get started](documentation/learn/getting-started.md) · [Guide](documentation/guide/_index.md) · [Performance](bench/perf/README.md) · [Vision](VISION.md)

<img src="website/static/images/screencast.gif" width="720" alt="A screencast of Manuscript: failure as values, ownership errors, promises, ms check --test, the call graph and a native build, each with a short caption.">

</div>

An agent can write a large diff faster than you can read it. `ms map --view review --diff` checks the program on both sides of a unified diff and ranks what changed, so an exported signature, a newly reached effect, and a new `?` come first.

Manuscript is a statically typed language that compiles to a native executable. Every value has one owner. This file is what the compiler, the tools, and the standard library in this repository do today. Each command block is output from a run of this tree's `ms` (`Manuscript 2026.11.0`).

## Review a diff before you read it

`ms` does not run git. You pass a unified diff. The working tree must be the diff's after state. The tool rebuilds the before state from the diff, checks both, and prints a fixed report. Equal inputs print equal bytes, including a SHA-256 digest. There are no timestamps and no generated sentences.

This after state is the program that was reviewed. Before the diff, `total` was private, `load` returned the string `"2,3"`, and `main` only printed `total([2, 3])`. The diff exports `total`, deletes `load`, and adds `save`, `note`, a file write, and a `?`.

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
import write_file from "@std/os/fs.ms"

export fn total(prices List[Int]) Int {
    var sum = 0
    for price in prices {
        sum += price
    }
    return sum
}

fn save(order String) Void! {
    return write_file("orders.log", order).wait()
}

fn note(n Int) Void {
    print(n)
}

fn main() Void! {
    print(total([2, 3]))
    save(f"n {total([1])}")?
    note(1)
}
```

```sh
git diff --no-renames | ms map ms.toml --view review --diff -
```

```text
MANUSCRIPT REVIEW REPORT  format 2
input   diff (1 files, 1 source, +12 -4)
result  4 need attention, 1 internal

1. SUMMARY
   changed entities      5
   contract              1
   effect                3
   error flow            0
   resource              0
   internal only         1

2. LOOK HERE FIRST
   #  TIER      ENTITY  CHANGE                                                                             REACH  WHERE           SCORE
   1  CONTRACT  total   visibility: private -> exported                                                    1      src/main.ms:3   13
   2  EFFECT+   main    private type: fn() Void -> fn() Void!; reaches: + std.fs.write; try sites: 0 -> 1  0      src/main.ms:19  12
   3  EFFECT+   note    added; reaches: + std.console.write                                                1      src/main.ms:15  9
   4  EFFECT+   save    added; reaches: + std.fs.write                                                     1      src/main.ms:11  9

3. EVIDENCE
   #  DETAIL
   1  id: src/main.ms#fn#total | score: contract +8, reach(1) +2, exported +3
   2  id: src/main.ms#fn#main | path: main -> save -> @std/os/fs.ms#fn#write_file | score: signature +1, effect_reach +6, error_flow +5
   3  id: src/main.ms#fn#note | score: added +1, effect_reach +6, reach(1) +2
   4  id: src/main.ms#fn#save | score: added +1, effect_reach +6, reach(1) +2

4. EFFECTS
   none

5. ERROR FLOW
   main try sites: 0 -> 1

6. RESOURCES
   none

7. DEPENDENCIES
   + src/main.ms imports @std/os/fs.ms

8. INTERNAL
   load (removed)

9. READING THIS REPORT
   Static analysis of checked source; tests are not run.
   INTERNAL means no tracked contract, effect, error-flow, or resource change; runtime behavior can still change.
   Use --explain <number|id> with --diff for evidence and a focused diagram.

digest sha256:baf7072af95f49dafcffdbbb78aaafe145c8bc762a239f03673aebb1d36b2829
```

How to read the rows:

- **CONTRACT** is an exported signature or a visibility change, or an exported declaration added or removed. In this diff it is `total` becoming exported. It is not a design-by-contract assertion. Those are not implemented.
- **EFFECT+** is a newly reached or newly permitted effect, with the call path to where it enters. `save` reaches `std.fs.write`. `note` reaches `std.console.write`. Effects are declared in comments and checked by lint. They are not enforced while the program runs.
- **ERROR** is a different `Result` error type, or a different number of `?` sites. `main` gained one `?`. That fact is in the ERROR FLOW section and in `main`'s score (`error_flow +5`). `main`'s tier is still EFFECT+, because a new effect outranks a new `?`.
- **RESOURCE** is a change in how many bindings the function closes at scope end. This diff did not change that count.
- **INTERNAL** is a body change with none of the above. `load` was removed and had no tracked effect, so it is listed there. The report says an INTERNAL edit can still change runtime behavior.
- **REACH** is how many other declarations call the changed one. `--explain 1` prints one finding in full. `--json` prints the same report as data. `--all` prints every row. The text form shows five rows per section.

`ms map` also draws the checked program without a diff. Views, from `ms help map`: `calls`, `overview`, `effects`, `errors`, `modules`, `flow`, `scope`, `tasks`, `types`, `ownership`, `review`, and `inspect`. This calls view is `hello.ms` below:

```text
CALL GRAPH
hello.ms::main [fn]
  -> @std/core.ms::print (function)
```

`ms map hello.ms --format html -o code-map.html` writes one offline file (76,676 bytes for that one-function program) with the views, the source, and checked types. It exits silently on success.

## A name the library does not have fails the check

<!-- manuscript-example: {"mode":"error","contains":"unknown binding println"} -->
```manuscript
fn main() Void {
    println("hi")
}
```

```text
unknown.ms:2:5: resolution: unknown binding println; there is no println: use print(value), which writes any value and a newline; for write errors or bytes import stdout from "@std/io/io.ms" and call stdout().write("text\n")
```

`ms check --only types` exits 1. The message names the cause and the spelling to use. The same shape is used for habits from other languages (`len`, `&&`, `None`, `unwrap`): the diagnostic names the Manuscript spelling.

## A mechanical repair is data the tool can apply

<!-- manuscript-example: {"mode":"error","contains":"cannot assign immutable binding count"} -->
```manuscript
fn main() Void {
    count := 2
    count += 1
    print(count)
}
```

`ms check --only types count.ms --json` exits 1 and prints:

```text
{
  "format": 1,
  "diagnostics": [
    {
      "code": "MS3060",
      "phase": "type",
      "message": "cannot assign immutable binding count; declare it with 'var count = ...' instead of 'count := ...'",
      "position": {
        "file": "count.ms",
        "line": 3,
        "column": 5,
        "offset": 36
      },
      "fix": {
        "position": {
          "file": "count.ms",
          "line": 2,
          "column": 5,
          "offset": 21
        },
        "end": {
          "file": "count.ms",
          "line": 2,
          "column": 13,
          "offset": 29
        },
        "replacement": "var count ="
      }
    }
  ]
}
```

`fix` is a byte range and a replacement. `ms check --only types count.ms --fix` applies it:

```text
ms: applied 1 fix in 1 file
Checked count.ms
```

The binding is then `var count = 2`. `ms help MS3060` prints `MS3060: Mutation` and `repair: declare the binding with var`. Fixes that are mechanical include a misspelling with one candidate, a missing standard import, `:=` changed to `var`, and a handful of other rewrites. An ownership error has no `fix` field: applying `.clone()` would hide a decision. `ms check`, `ms test`, `ms run`, `ms build`, and `ms map` accept `--json`. A runtime fault is a `fault` object in that JSON, not a line you have to scrape.

## Search stays short

`ms search` looks up a project or standard-library name. The default is 5 matches. `--limit` above 10 is capped at 10. A long description is clipped, a declaration page stops and tells you the rest of the count, and output past 3,500 bytes is cut with `[... output cut; use a longer name ...]`.

`ms search read file`, run outside this repository so the matches are the standard library:

```text
fs.FileHandle.read_file  operation  std:@std/os/fs.ms
  fn read_file(max_bytes Int? = null) Result[Bytes, Error]
  // Reads the remaining bytes from the current position; at the end of the file it
  details: ms search fs.FileHandle.read_file
fs.read_file  fn  std:@std/os/fs.ms
  fn read_file(path String, max_bytes Int? = null) Promise[Bytes] { ... }
  // Starts reading a file fully into memory and returns its promise. Supply `max_bytes`
  effects: std.fs.read
  details: ms search fs.read_file
fs.FileHandle.read_lines  operation  std:@std/os/fs.ms
  fn read_lines(max_bytes Int? = null, max_lines Int? = null) Result[List[String], Error]
  // Reads from the current position to the end and returns the lines with their `\n`
  details: ms search fs.FileHandle.read_lines
fs.FileHandle.read  operation  std:@std/os/fs.ms
  fn read(max_bytes Int? = null) Result[Bytes?, Error]
  // Returns the next chunk of at most `max_bytes` (and never more than 64 KiB), or null
  details: ms search fs.FileHandle.read
tree.FileTree.read  operation  std:@std/os/tree.ms
  fn read(path String, max_bytes Int? = null) Result[Bytes, Error]
  // Reads a whole file; more than `max_bytes` bytes returns `EOVERFLOW`. A missing
  details: ms search tree.FileTree.read
```

`ms search prelude.List` prints the type and then `... 12 more; use ms search prelude.List.<member>`. Inside this repository, `ms search parse --limit 20` still printed 10 matches and `+434 more project matches; use a longer name or --limit`.

## One owner, checked at compile time

A value has one owner. A parameter is borrowed. `var` is what a callee may change. The last use moves the value. `.clone()` is the copy. There is no garbage collector and no lifetime annotation to write.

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

`List`, `Map`, and `Set` are owned values. `xs[i]` borrows an element. Records (`type`) and tagged unions (`enum`) are nominal. An interface is a set of method signatures, and a type meets it by its own methods. Generics are written `List[T]` and `fn id[T](value T) T`. There is no `any` and no reflection API. Typed JSON is rejected at compile time unless the type is `Data`.

## Effects are a lint

A function is pure unless a comment above it, or a header comment on the file, permits what it reaches. `// ms: effect NAME` names an effect and hides the body from callers. `ms check --only lint` warns, and names the call chain. `main`, `test`, and `fixture` are not checked. A warning does not fail the command unless you pass `--deny-warnings`. Nothing at run time refuses a call the lint would have warned about.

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
1 warning; warnings do not fail ms check --only lint; pass --deny-warnings to fail on them
```

The command exits 0.

## Failure is a value, and overflow is a fault

`T?` is a value or `null`. `T!` is `Result[T, Error]`. `?` returns the error. `Error` carries a message and a kind such as `ENOENT` or `EINVAL`. A programming fault is different: the runtime prints it and exits 134.

A constant that always overflows is a compile error:

<!-- manuscript-example: {"mode":"error","contains":"overflows Int"} -->
```manuscript
fn main() Void {
    print(9223372036854775807 + 1)
}
```

```text
overflow.ms:2:31: type: 9223372036854775807 + 1 overflows Int and always faults; use a smaller value or a wider type such as BigInt
```

A computed overflow runs and then faults:

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
fn add(a Int, b Int) Int {
    return a + b
}

fn main() Void {
    print(add(9223372036854775807, 1))
}
```

```text
Int overflow; the result does not fit in signed 64 bits, so bound the operands or use BigInt
  at rt-overflow.ms:2 in add
  at rt-overflow.ms:6 in main
```

The process exits 134.

## A scope closes what it owns

`open` returns a file. The binding closes it when the scope ends, including when `?` returns. This program printed `true`:

<!-- manuscript-example: {"mode":"run","stdout":"true\n"} -->
```manuscript
import open from "@std/os/fs.ms"

fn main() Void! {
    file := open("hello.ms")?
    chunk := file.reader()?.next()?
    print(chunk != null)
}
```

## Concurrency is an ordinary call

There is no `async` and no `await`. `promise` starts work on a thread the runtime picks. `wait` takes the result. The lambda borrows what it captures.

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

The same module exports `wait_all`, `wait_first`, and `cancel_switch`. `pipe` in `@std/io/io.ms` connects two sides of a buffer. Streams pull with `next`. Dropping a promise cancels it. A parked promise's resident memory is recorded in [bench/perf/tasks/README.md](bench/perf/tasks/README.md): on 2026-11-04, revision `1e1b2d4a`, a Linux sandbox with 4 vCPUs, a sleep task was 5.0 KB resident while parked and 3.8 KB after idle hibernation, at both 100,000 and 1,000,000 tasks. That page was not re-run for this file.

## Tests, properties, benchmarks, profiles

`test` blocks sit next to the code. `ms test` prints a count:

<!-- manuscript-example: {"mode":"test"} -->
```manuscript
import expect_equal from "@std/test/test.ms"
import check, ints, lists from "@std/test/property.ms"

test "reverse twice" {
    check("reverse twice", lists(ints(-5, 5)), xs => expect_equal(xs.reversed().reversed(), xs))?
}
```

```text
1 tests, 0 failed
```

`check` draws values and shrinks a failure. `ms test prop.ms --fuzz 2s` keeps drawing until the budget:

```text
fuzzing property 'reverse twice' from seed 6109998425865410677 (rerun with --seed 6109998425865410677)
1 tests, 0 failed
```

That is a time budget and a shrinker. It is not a coverage-guided fuzzer.

`ms bench` times a `bench` block and counts allocations. This body is a constant loop, so the time is not a language claim. The line is what the tool prints, including the counts:

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
fn sum_to(n Int) Int {
    var total = 0
    for i in 0..n {
        total += i
    }
    return total
}

bench "sum to one hundred" {
    sum_to(100)
}
```

```text
BENCH bench.ms::sum to one hundred: 4.008 ns/op median (min 3.903 ns, mean 3.974 ns, max 4.009 ns, stddev 0.050 ns; 14733276 iterations x 3 samples; cpu 3.974 ns/op; 0 allocs, 0 bytes, 0 list copies, 0 string clones per op)
1 benches, 0 failed
```

`--json` adds those counts. `--baseline` can fail the command when a count rises. `--ops` counts MIR operations.

`ms run --profile --out-dir <new directory>` writes `profile.folded`, `profile.pb` (pprof), `top.txt`, `program`, and `manifest.json`. A one-line program produced 0 samples and the tool said to run longer. Builds keep frame pointers and DWARF line tables. `MS_PERF_MAP=1` writes a perf map.

## One toolchain

`ms --help` lists the commands:

| Command | What it does |
| --- | --- |
| `check` | Types, formatting, and lint. `--only types`, `--only lint`, or `--only fmt` runs one. `--test` also runs tests. `--json` reports each step. `--watch` rechecks on save. `--fix` applies the `fix` field. |
| `fmt` | Formats in place. `--check` reports drift. Zero configuration. |
| `build` | A native executable. `--build-type` is `Debug`, `Release`, or `MinSizeRel`. `build` defaults to Release. `--emit mir` or `--emit ir` prints the lowered program instead of linking. `--static` on Linux links musl. |
| `run` | Builds and runs. Defaults to Debug, which is a light LLVM pipeline. `--profile` samples. `--json` captures stdout and a fault. `--` passes arguments through. |
| `test` | Runs `test` blocks. `--filter`, `--timeout`, `--json`, `--fuzz`. |
| `bench` | Times `bench` blocks and counts allocations. |
| `map` | Call graph, review report, or `--view inspect` JSON. |
| `init` | Writes `ms.toml`, `src/main.ms`, `test.ms`, `.gitignore`, and `.gitattributes`. `--lib` makes a library. `--workspace` makes an app and a library. `ms init /tmp/init-demo` printed `Created project in /tmp/init-demo` and wrote those files. |
| `add`, `install`, `remove` | Git dependencies. `install` pins the commit and a content hash in `ms.lock` and fails if the bytes differ. |
| `search` | Bounded lookup, above. |
| `lsp` | Language server on stdin and stdout. `extensions/vscode` launches it. |
| `help` | Command help, or `ms help MS3060` for a diagnostic code. |
| `dev` | Tools for working on the compiler. |

Linking uses the `lld` bundled with the build. A user program does not need a C compiler. On Linux the default link is glibc 2.28 or newer. `ms build hello.ms -o hello-bin` printed `Built hello-bin`, and the binary printed `ready`. `ms build hello.ms --emit mir` printed the lowered `fn @main`.

Debug, Release, and MinSizeRel do not change language rules. Release keeps symbols so a profile can name functions. MinSizeRel strips them.

## The standard library

These modules are source in `src/stdlib/`. Decoders for JSON and the other structured formats are generated for a `Data` type at compile time.

Data and text: `json`, `yaml`, `toml`, `csv`, `xml`, `html`, `encoding`, `utf8`, `uuid`, `jwt`, `pem`, `semver`, `diff`, `quote`, `config`, `histogram`, `checksum`, `regex`, `text`, `unicode`.

This program printed `{"name":"ada","enabled":true}`:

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

Network: `http`, `tls`, `fetch`, `websocket`, `sse`, `url`, `router`, `mail`, `mime`, `ip`. A listener without `TlsOptions` serves HTTP/1.1. With `TlsOptions` it serves HTTPS and negotiates HTTP/2 or HTTP/1.1. This listener typechecks; it was not started:

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
import HttpRequest, HttpResponse, buffered from "@std/net/http.ms"
import serve from "@std/net/net.ms"

fn handle(request HttpRequest) HttpResponse {
    return HttpResponse(200, f"hello {request.path}".to_bytes())
}

fn main() Void! {
    server := serve("127.0.0.1:0", buffered(handle))?
    print(f"{server.address()}")
    server.wait()?
}
```

Files, processes, and bytes: `os/fs`, `os/path`, `os/process`, `os/env`, `os/system`, `os/tree`, `io`, `streams`, `archive`. `archive` packs and unpacks archives and compresses bytes.

Crypto, in `crypto/crypto.ms`: SHA-2 and SHA-3, HMAC, PBKDF2, HKDF, AES-GCM, AES-CTR, AES-CBC, Ed25519, ECDSA and ECDH (P-256, P-384, P-521, X25519), and RSA. `hash.ms` is the non-cryptographic hashes and CRCs. `blake2.ms` and `chacha20poly1305.ms` are separate modules.

Numbers and collections: `math`, `big`, `decimal`, `complex`, `statistics`, and the prelude `List`, `Map`, and `Set`. Also `deque`, `queue`, `bitset`, `sorted`, and `itertools`.

Images: PNG, JPEG, BMP, and PPM under `image/`.

Programs: `log` (levels, JSON records, a rotating file), `cli/command` (subcommands and flags), `cli/table`, `cli/terminal`, `random` (OS entropy and a seeded generator), `time`, and `concurrency/resilience` (`retry` with a delay cap).

Tests: `expect_equal` and the other assertions, property generators, golden files, and `bench`.

## Speed, measured

The compiler emits native code through LLVM. Numbers below are Manuscript's own, from a dated page that names the revision and the machine. They were not re-run for this file. Same-machine comparisons with C, Rust, and Go live on those pages. A number from one machine is not a number from another.

- Compile a generated 122,957-line project (1,001 files, about 12,000 functions), 4 cores, Linux, one run, 2026-11-16, revision `9f09fd55`: cold Debug 5.94 s, cold Release 41.07 s. [bench/perf/compile-time/results.md](bench/perf/compile-time/results.md). That page says differences under 0.5 s are noise.
- Parked promise memory: the 5.0 KB / 3.8 KB figures in the concurrency section, from [bench/perf/tasks/README.md](bench/perf/tasks/README.md).

The suite index is [bench/perf/README.md](bench/perf/README.md). It covers kernels, whole programs, JSON, HTTP, and the standard library. Quote a figure from the page that records it.

## Install

Build from source. That is the path that works in this tree today.

Prerequisites are clang, CMake 3.25 or newer, and Ninja. From the repository root:

```sh
cmake --preset ci
cmake --build --preset ci
cmake --build --preset ci --target llvm-lib
```

`ms` is `.artifacts/build/ci/src/cli/ms`. `make build` is the same configure and build, and it fetches the LLVM library. Linking uses the pinned `lld` at `.artifacts/build/ci/lld/ld.lld`. If `lld` is not on `PATH`, set `MS_LLD` to that file. This machine needed that. `MS_LLVM` overrides the library path. The build tree's `ms` finds the fetched library without it.

The install scripts download a GitHub release archive. They are the path after a release exists. They do not work today. On 2026-11-29 both of these URLs returned HTTP 404, and `https://github.com/manuscript-lang/manuscript/releases` itself returned 200 with no release to download:

- `https://github.com/manuscript-lang/manuscript/releases/latest/download/manuscript-linux-amd64.tar.gz`
- `https://github.com/manuscript-lang/manuscript/releases/download/v2026.11.0/manuscript-linux-amd64.tar.gz`

After that release is published, the scripts are:

```sh
curl -fsSL https://manuscript-lang.github.io/manuscript/install.sh | sh
```

```powershell
irm https://manuscript-lang.github.io/manuscript/install.ps1 | iex
```

`MS_VERSION=2026.11.0` selects the tag `v2026.11.0`. The default is `releases/latest`. The script checks SHA-256 and installs `ms` under `~/.local` (`%USERPROFILE%\.ms` on Windows). The archive names it requests are `manuscript-linux-amd64.tar.gz`, `manuscript-linux-arm64.tar.gz`, `manuscript-darwin-amd64.tar.gz`, `manuscript-darwin-arm64.tar.gz`, and `manuscript-windows-amd64.zip`, `manuscript-windows-arm64.zip`, each with a `.sha256` beside it.

The agent skill installer (`install-skill.sh`, `install-skill.ps1`) downloads `manuscript-skill.tar.gz` and its `.sha256` from the same release. That URL 404s until the asset is uploaded. The script is in the repository at `website/static/` and does not need a compiler once the archive exists.

`.msversion` in this tree is `2026.11.0`. `ms --version` prints `Manuscript 2026.11.0`.

## Not in this release

These are not implemented. The review report and the checker do not do them.

- Design-by-contract assertions. The review report's CONTRACT row is an exported signature or a visibility change.
- Runtime enforcement of effects. Effects are the MSL116 lint.
- Mutation testing.
- Tamper locks on checks or on the review digest. The digest detects a changed report. It does not lock the tool.
- A coverage-guided fuzzer, or a sanitizer flag on user programs. `ms test --fuzz` is the property-test budget above. The `sanitize` CMake preset builds this compiler with ASan and UBSan. It is not an `ms` option.

## Where the language stands

Manuscript is in beta. From 2026.11.0 the frozen parts are the block and function syntax, `:=` and `var`, text literals, records, enums, `match`, `Optional`, `Result`, `?`, the one-owner rules, `promise` and `wait`, `import` and `export`, the keys of `ms.toml`, the `--json` shapes, and the diagnostic code numbers. Standard-library names outside that core may still change. The list is [what is frozen](documentation/core-language/stability.md).

`ms init hello` is a first program once `ms` is on your `PATH`. The guide and the language reference are linked at the top.
