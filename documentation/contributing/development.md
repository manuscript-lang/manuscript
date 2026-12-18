+++
title = "Development, checks, and publishing"
weight = 2
+++

# Development workflow

Run commands from the repository root. `.node-version` pins Node. `ms` is built with CMake, Ninja and clang (`cmake --preset ci`, see [src/README.md](https://github.com/manuscript-lang/manuscript/blob/main/src/README.md)); repository tools in `tools/` then run with that `ms`. Book work needs Hugo Extended 0.146.7 or newer. Application builds use [cached or locally configured linking tools](../developer-tooling/how-it-works.md#build-tools-and-local-setup).

C/C++ editors using clangd read the repository's `.clangd`, which selects
`.artifacts/build/ci/compile_commands.json`. Run `cmake --preset ci` in this
checkout before opening C files, and build that preset for generated headers.
Reconfigure `ci` after changing compiler flags or CMake settings. Configuring
`release` or `stats` does not switch the editor's flags.

To use another preset in clangd, configure it and set `CompileFlags.CompilationDatabase`
to its absolute build directory in your [user clangd configuration](https://clangd.llvm.org/config#files).
User configuration takes precedence over the repository default. For other C/C++
language servers, select the intended preset's `compile_commands.json` explicitly.
Check the language-server log for the loaded database and compile command if
headers appear missing.

The debugger display helpers in `tools/debugger/` are Python (gdb and lldb embed it). Their layout-decoding C test needs Python 3 as `python3` or `python`. It fails, not skips, without Python, and `make doctor` reports it. Every CI runner image (Linux, macOS and Windows, both architectures) has it.

```sh
make doctor
make verify
```

- `make doctor` first builds `ms`, then reports available and missing prerequisites (git, tar, cmake, ninja, clang, a C compiler, Python, Node, Hugo). If you already have a built compiler, run `.artifacts/build/ci/src/cli/ms run tools/doctor.ms` to inspect the environment directly.
- `make verify` runs `make repo-check`, `make bench-check` (benchmark sources and tool tests), `make docs-check`, and `make licenses-check`. `ctest --preset ci` runs the C tests and `cmake --build --preset ci --target lint` runs `ms_lint` (banned calls, layering). `cmake --build --preset ci --target format-check` checks the C layout against `src/.clang-format` with clang-format 18, and `--target format` rewrites it.
- `make build` configures and builds the `ci` preset into `.artifacts/build/ci/src/cli/ms`; `cmake --preset release` builds the release `ms` that CI packages.
- `make docs`, `make licenses`, and `ms fmt` write corrections and generated output explicitly.

The C `ms` is the compiler; `tools/ms1/` is an experimental self-hosted compiler and benchmark workload ([tools/ms1/README.md](../../tools/ms1/README.md)). ms1 has no root build targets: its scripts live in `tools/ms1/scripts/` and build it with the C `ms` by hand (see its README).

`make repo-check` runs `tools/repo-check.ms` with the built `ms` (it also runs in pull request CI): `ms fmt --check` over the repository's `.ms` files, `ms check --only lint --syntax` for nested matches in `.ms` files and Markdown fences (`manuscript`, `ms`, `text`; a `// manuscript:allow-nested-match <reason>` line before a match allows a fixture), `ms check --only lint --deny-warnings` over repository `.ms` sources, the `.msversion` calendar version and VS Code extension pin, the `ci.yml` triggers, wiki index/link integrity, the standard-library rules in `tools/stdlib-rules.ms`, and the license inventory. Keep examples and remedies flat; see [flat match flow](../core-language/control-flow/pattern-matching.md#keep-match-flow-flat).

- Allowance: a deliberate regression puts `// manuscript:allow-nested-match <reason>` before one inner match in a `tests/*.ms` fixture.
- Each allowance covers one match; implementation and documentation cannot opt out.

For a focused edit, first run the test that exercises the changed behavior. Use the full gate before merging compiler or runtime changes:

```sh
make verify-full
```

It adds `make conform` (the conformance corpus in `tests/`), `make book-check`, and `make dist-check` (package the binary and run the archive on the hello example). Set `HUGO=/path/to/hugo` if it is not on PATH.

## Conformance

`make conform` builds `ms` and replays the run, check, and test phases of `tests/` against it (`tools/conform-run.ms`), excluding fixtures tagged `aliasing`, and the parse phase for every fixture. `CONFORM_SHARD=i/n` splits the run. `make conform` runs all four phases and `tools/conform.ms check --only lint`. `make conform-release` replays the run and test phases with the Release build (CI replays Debug); it runs nightly. `ms run tools/conform.ms -- <command>` has the other corpus commands (`list`, `stats`, `lint`, `retag`, `diff`, `fuzz-gen`, `fuzz`, `harvest`; see the [corpus guide](https://github.com/manuscript-lang/manuscript/blob/main/tests/README.md)).

The counting runtime is a separate build: `cmake --preset stats && cmake --build --preset stats` compiles the runtime with `MS_STATS` into `.artifacts/build/stats`, and its `ms` makes every program print `ms-rt live blocks at exit: N` (and `ms-rt counts: allocs=… list_copies=… string_clones=…`) on standard error; `MS_PARK_COUNT=1` adds `ms-rt parks: N`, `MS_CANCEL_AT_PARK=k` cancels the k-th park, and `MS_STATS_TRACE=1` prints the allocation site of each live block (resolve the addresses with `addr2line -e <executable>`). `make leak-check` runs corpus programs and `tests/lang` tests against it and fails when any leaves live heap blocks; `make cancel-sweep` cancels each test at every park; `make count-check` (also run on PR CI) compares `tests/checks/ownership-counts` with `// expect-debug:`, `// expect-release:`, and `// expect-stdout:` lines; `make ownership-fuzz` runs random move/borrow/closure programs (`cancel-sweep` and `ownership-fuzz` run nightly). The tools build the preset themselves (`tools/lib.ms` `use_stats_runtime`). Design: [stats variant](../../design/proposals/c-runtime-stats-variant.md).

`MS_POISON_SLOTS=1` makes the compiler write a volatile `0xDD` fill over a shared stack cell right after the instruction that reads its occupant last (`mir_cell_conflicts` reports the deaths, `emit_poison_fills` writes them), so a view or pointer that outlives its slot reads garbage in every build instead of depending on what the optimizer reuses the cell for. Use it when a result differs between Debug and Release, and run the corpus with it after changing slot sharing or a runtime function that returns a pointer into its argument (`make poison-check`). It changes the generated code and is part of the build options, so cached builds do not mix.

`make copy-check` builds the corpus programs and test fixtures with `MS_COPY_PROBE=1`, which makes the compiler print every `copy` of an object value (a closure, interface or runtime object, or a value holding one) left in the lowered code. Such a value has one owner and is duplicated only through `.clone()`, so each line names a lowering site to fix, and the sweep fails while any remain. `MS_COPY_PROBE=strict` makes a single build fail on them instead. Lowering itself always fails the build (an internal error naming the lowering site and source position) when a borrowed place reaches an owning position without a declared copy. Pass files to sweep instead (`.artifacts/build/ci/src/cli/ms run tools/copy-check.ms -- path.ms`).

`make count-check` checks allocation counts, allocated bytes, runtime list copies, string clones, and cleanup stdout order across Debug and Release (`tests/checks/ownership-counts/*.ms`); a change that raises a count states why and updates the expectation headers in the same commit. Inline list clones allocate and copy without a runtime call, so `alloc_bytes` is the reliable copy signal.

`make resource-matrix` generates one program per standard operation that stores, returns or discards a one-owner resource, per call form (direct, or a method value called later) and argument form (temporary or named), and runs each one the checker accepts in Debug and Release. Each program must exit normally and close every resource it made exactly once (`mk` prints `made-N`, `close` prints `closed-N`); a combination the checker rejects is skipped. The tool also lists the declarations of List, Map, Set, nullable and Result (`ms search prelude.<Type> --json`) and fails when an operation that mentions a type parameter has neither a row in `operations()` nor a reason in `exempt()` in `tools/resource-matrix.ms`.

`make close-matrix` is the sibling for language constructs. It generates one program per resource shape (a bare resource, a nullable, a List, a Map, a `type`, an `enum`, a Result, a list of Nullables) and construct that ends or moves its life: scope end, early return, `?` error, loop exits, reassignment, by-value arguments (direct, method, method value, function value, interface, generic, later `?`), returned owners, closure capture and escape, promise capture and cancellation, explicit close, `if v := x`, `match` and destructuring. The oracle is the same: exit normally and close every made resource once, in Debug and Release. Add a construct to `constructs()` in `tools/close-matrix.ms` when a new construct moves, drops or closes a value; `-- rejects` lists the combinations the checker refuses.

`make stress-sched` runs stdlib `test` fixtures under `MS_SCHED_STRESS=1` (`src/runtime/entry/start.c`), which schedules every promise onto an idle thread other than its creator (except promises pinned to their creator such as live streams or the terminal) so 1-in-N ordering bugs surface deterministically. A file that fails under stress but passes without it fails the target; `STRESS_CHANGED=<ref>` runs only fixtures changed since `<ref>`. Nightly CI runs it; do not run placement-asserting C tests with `MS_SCHED_STRESS=1` set.

Keep Manuscript source out of C strings. Diagnostics and run output belong in `tests/diagnostics/` or `tests/lang/` (record with `ms run tools/conform-run.ms -- --record`).

Write source assertions with `@std/test/test.ms` and propagate their Results: `expect_equal(expect_ok(operation())?, value)?`. Fault messages are asserted in `.ms` tests with `expect_fault`. For callbacks that must be skipped, record invocations and assert that the record stays empty.

`make stdlib-bench` prints per-case ns/op for `bench/perf/stdlib`. `BENCHREPEATS` sets the sample count per case and `BENCHFILTER` narrows the cases. Add cases as `bench` blocks in `bench/perf/stdlib/*_bench.ms` (a `fixture` built by `make_fixture` keeps setup out of the timing). It is a profiling guide, not a gate.


Complete tutorial fences carry a `manuscript-example` JSON comment giving `test` or `run`, arguments, and expected stdout (more fields in [cookbook](../cookbook/command-line.md)).

A snippet that leaves names free is marked `"mode":"fragment"`. It is parsed only, unless the marker lists the free names as parameters, `"given":["raw String"]`, in which case it is type-checked too: its imports and every standard name it uses must resolve, and its names must resolve and its calls must type-check. A `"context"` string adds declarations the snippet assumes, such as a type or helper. `"mode":"error"` expects `ms check` to fail, and `"contains"` names the message it must show. Every `manuscript` fence in `documentation/` and `src/stdlib/` needs a marker; use a `text` fence for pseudo-code. Prefer `given` for new fragments. `docs-check` runs `tools/example-check.ms` over the book, the standard-library descriptions (fences in `//` comments too), the agent skill, the wiki and the README, so a syntax change that leaves a stale example fails the build; `ms run tools/example-check.ms -- <files>` checks named files. A `run` example is checked there, not run.

`make dist` packages with `cmake --build --preset ci --target dist` (`manuscript-<version>-<os>-<arch>.tar.gz`, `.zip` on Windows: `bin/ms` and `lib/ms/` with the runtime archives, startup files, the shared LLVM library of `toolchain/llvm-lib.lock` and the pinned `lld` of `toolchain/lld.lock`); `--target dist-smoke` unpacks it with an empty `PATH` and builds, runs and tests the hello example. The six-platform CI runs both and uploads the archive.

## Preview and publish the book

Author guides in `documentation/`; standard-library descriptions live above declarations in `src/stdlib/*.ms`. Site config, assets, and the vendored theme live in `website/`. Lexical rules live in `extensions/vscode/syntaxes/manuscript.tmLanguage.json`.

```sh
make docs
make book-check
make book
hugo --source website server --bind 127.0.0.1 --port 4000 --renderToMemory
```

- `make docs-check` validates source documentation and description policy without writing generated Markdown.
- `make docs` rebuilds the ignored tree in `.artifacts/docs/`, removing obsolete pages.
- `make book-check` generates that tree, then validates links, highlighting, and published pages under a project URL prefix.
- `make book` writes the site to ignored `.artifacts/book/`. It passes `--cleanDestinationDir` so removed modules do not survive.
- `make docs-coverage` writes `.artifacts/stdlib-doc-coverage.json`, inventorying every public declaration and member. The same quality and new-gap gate runs in `make docs` and `make docs-check`: describe behavior, units, defaults, errors, or ownership, not names or signatures.

The book uses vendored Hugo Book v13; put styling in `website/assets/_custom.scss`, behavior in `docs.js`, overrides in `website/layouts/`, never the theme. `.msversion` supplies release labels; older sites go in `website/data/docs_versions.toml`. See [maintenance](maintenance.md) for pins and releases.

## Continuous integration

[`ci.yml`](https://github.com/manuscript-lang/manuscript/blob/main/.github/workflows/ci.yml) runs the checks. Pull requests use the Linux matrix and the required `Platform checks` result. Scheduled and manual runs cover the full platform matrix.

- **Pull request: the Linux legs.** `linux-amd64` and `linux-arm64` each build the `ci` preset and run `ctest`, `lint`, `e2e-check`, `repo-check`, `docs-check`, `conform`, and `count-check`, and the `Time budget` job fails a run over ten minutes. A newer commit cancels the earlier run. (`dist-smoke` runs on `main` and manual runs.)
- **`main` after every push and manual runs:** runs on `main` (a push starts one; while it runs only the newest push waits; a 30-minute schedule is a backstop, since GitHub drops most scheduled runs) cover all six platforms (`linux`, `darwin`, `windows` × `amd64`, `arm64`) and keep the macOS and Windows caches warm. Manual `workflow_dispatch` takes `platforms` (`all` or `linux`) and runs all six platforms when `all` is chosen. [`pages.yml`](https://github.com/manuscript-lang/manuscript/blob/main/.github/workflows/pages.yml) builds and publishes the book to GitHub Pages on pushes to `main`.
- **Ruleset:** require `Platform checks`, the sum of the platform legs.

[`nightly.yml`](https://github.com/manuscript-lang/manuscript/blob/main/.github/workflows/nightly.yml) runs `make cancel-sweep`, `make poison-check`, `make view-matrix`, `make stress-sched`, `make conform-release`, `make close-matrix`, `make resource-matrix`, `make ownership-fuzz`, `make bench-gate`, `make perf-counts`, and the 3-platform PostgreSQL package check on `main` every night and on demand. `perf-counts` runs four suite programs under callgrind and opens an issue naming the commit range when one executes more than 3% more instructions than `bench/perf/counts.txt`; refresh the file with `ms run tools/perf-counts.ms -- --update` when a cost is deliberate. A failure is a bug to file and fix at its cause.

Release tags package through [`dist.yml`](https://github.com/manuscript-lang/manuscript/blob/main/.github/workflows/dist.yml), called from `release.yml`: each platform builds with the `release` preset (Linux inside manylinux_2_28 so `ms` and the programs it links keep the glibc 2.28 floor), assembles `manuscript-<os>-<arch>` with the `dist` target and runs `dist-smoke`; every target gates there, and matching `v*` tags publish archives. `release-rehearsal.yml` runs the same jobs plus the installers on any branch without publishing.

## Generate the standard library reference

`tools/docgen.ms` renders the snapshot `ms dev doc` prints (`src/tooling/guide.c` reads `src/stdlib/*.ms`), so signatures, bounds, fields, cases, and operations have one authority. Integration tests compare native conventions against it.

Generated references live in `.artifacts/docs/documentation/standard-library/reference/` and are mounted by Hugo. `website/static/stdlib.md` and `stdlib.json` (versioned, sorted schema) are generated and ignored by Git; `website/static/llms.txt` points to the plain-text API. Change source or generators, then run `make docs` and the book checks; never hand-edit generated output.
