+++
title = "Commands and editor setup"
weight = 2
+++

# Commands and editor setup

Install an `ms` binary from [Manuscript Releases](https://github.com/manuscript-lang/manuscript/releases), or [build it from source](../contributing/development.md). One binary covers formatting, lint, editor support, builds and debugging. See [build setup](how-it-works.md) and [debugging](debugging/debugger-integration.md) for the tools each task uses.

## Choose the next command

Run project commands from the directory containing `ms.toml`. For a single-file tool, replace `ms.toml` with its `.ms` filename.

| Your task | Command | Result |
| --- | --- | --- |
| Check a change before running it | `ms check ms.toml` | A status for the types, formatting and lint steps; `--only types` for the type check alone |
| Apply consistent layout | `ms fmt ms.toml` | Formatted files; silent on success |
| Check formatting in CI | `ms fmt ms.toml --check` | Names files needing changes; leaves source untouched |
| Check code, formatting, lint and tests together | `ms check --test ms.toml` | A status for each step; nonzero if a step fails |
| Find an API | `ms search json` | A bounded page of matching declarations |

For a complete example with its output, start with the [first-program workflow](../learn/getting-started.md). The sections below explain command options and the structured results that automation reads.

- Bare `ms` prints help. `ms --version` prints the compiler version.
- Command-line arguments must be valid UTF-8; invalid OS arguments return usage status 2.
- Long options take `--output path` or `--output=path`; only the first `=` splits, so `--output=api=v1.md` writes `api=v1.md`. Required values cannot be empty.
- Arguments after `--` are forwarded to the application unchanged.
- Commands taking one source input also accept a project directory with `ms.toml`. Native commands select one application entrypoint.
- `ms check --only types <targets> --fix` and `ms check --only lint <targets> --fix` apply available machine-applicable diagnostic fixes in place, then report what remains. They skip overlapping edits and cannot be combined with `--watch`. See the [diagnostic fix contract](source/diagnostics.md#json-diagnostics) for the supported repairs and JSON fields.
- A failed source read or write while applying `--fix` returns status 1 and appears in the diagnostics, including `--json`. Independent writable files are still fixed and rechecked.
- Final stdout handling reports failed writes or flushes with status 1 when the command would otherwise succeed. It preserves existing nonzero statuses and does not add a failure for a broken pipe.

## Commands for agents

These commands answer questions the compiler commands do not, and print only what you need to act.

| Command | Behavior |
| --- | --- |
| `ms search [<name or words>... \| <path>]` | Fuzzy, case-insensitive lookup over project and standard-library symbols (`--limit n`, default 5, max 10 total matches; `--json`). Project matches come first and print `file:line:column`, type, description, and up to five uses; standard matches fill remaining places and print signature and path. A lone module or declaration path (`json`, `prelude.List`, `prelude.List.sorted`) prints that page, capped near 3.5 KB; no argument lists modules |

Pair them with `ms check`, `ms fmt --check`, `ms check --only lint`, and `ms test`, which print compact diagnostics (`--json` for complete documents).

## Selecting independent analysis inputs

`ms check --only types` and `--only lint` accept multiple `.ms` files, directories, and `ms.toml` projects. `ms check --only types src utilities.ms --json` checks each input independently; declarations are not combined and no `main` or test runs. Native commands take one entrypoint.

- A directory with `ms.toml` selects that project.
- A directory without one recursively selects `.ms` files, skipping hidden, `vendor`, and `node_modules` directories, directory symlinks, and nested projects. Select nested projects explicitly; explicitly selecting an excluded path is allowed. File symlinks must stay inside the directory.
- Standalone directory discovery requires UTF-8 source filenames and visited directory names; invalid names are selection errors.
- A file target uses the nearest `ms.toml` in its directory or an ancestor as its import root and alias source, so entry files can share a library above them (`../lib.ms`); the file stays the only entry and nothing else in the project is checked. Without one, the file's own directory is the root. Select `ms.toml` for project-wide checking.
- Use `--` before filenames beginning with `-`. `fmt` keeps its own [directory and manifest discovery](source/formatting.md).

Targets, imported diagnostics, and documented modules are deduplicated and ordered by displayed path and position. Paths inside the invocation directory are relative; others are canonical absolute paths.

- `check` and `lint` continue after an error and return 1 for any failed selection, source error, or lint error finding (any finding with `lint --deny-warnings`). Their `format: 1` JSON collects all diagnostics. Empty selections succeed with empty arrays. Usage errors return 2.

## Machine-readable native results

`ms build <input> --json` write one `format: 1` document to stdout. Usage errors return 2 on stderr with no JSON. Stderr stays stderr.

| Field | Meaning |
| --- | --- |
| `command`, `build_type` | `build`, and the native build level |
| `source_root`, `output` | Source root and absolute executable or bundle destination |
| `completed`, `exit_code` | Build success or normal process completion, and CLI status |
| `reason` | Optional `compile_error`, `build_error`, `artifact_error`, `execution_error`, `output_error`, `program_exit`, or `interrupted` |
| `artifacts` | Planned artifacts in stable order, each with `kind`, absolute `path`, and `state` |
| `stdout`, `stdout_base64` | Captured application text, or base64 for invalid UTF-8 (then `stdout` is empty) |
| `diagnostics` | Source diagnostics or `MSN001` operational errors; an array even when empty |

Artifact `state` values:

| State | Meaning |
| --- | --- |
| `verified` | Builder or reference step succeeded |
| `written` | New or changed file |
| `preserved` | Unchanged existing file |
| `missing` | Absent file |
| `unavailable` | Path cannot be read as a regular file |

A failed check preserves prior files and creates no capture directory. Only a completed build establishes a valid executable and metadata pair; a partial result identifies any partial output.

A nonzero application exit keeps its status with `completed: true` and `reason: "program_exit"`. A signal-terminated process has `completed: false` and `reason: "interrupted"`. Arguments after `--` pass unchanged, and profiles still require a new directory.

## Machine-readable checks and tests

`ms fmt <targets> --check --json`, `ms test <input> --json`, and `ms run <input> --json` write one `format: 1` document to stdout. Usage errors return 2 on stderr with no JSON. `fmt --json` requires `--check`; `test --json --watch` is rejected.

`ms run --json` captures the program's output and reports `exit_code`, `stdout`, `stderr` and `diagnostics`. Compile errors return `reason: "compile_error"` with diagnostics. It returns the program's own exit status.

A program that ends in a runtime fault (exit status 134, or 139 for `stack_overflow` and `out_of_memory`) adds a `fault` object. `ms test --json` adds the same object to a test that faulted. Its fields:

- `kind`: `division_by_zero`, `overflow`, `index_out_of_range`, `stack_overflow`, `out_of_memory`, `deadlock`, `incomplete_cleanup`, or `fault`, chosen by the runtime entry point that raised it. An absent `Map` key reports `fault` with `map key not found: <key>`.
- `message`, which carries the offending values.
- `position` and `trace` (`function`, `file`, `line`, innermost first, `repeated` when frames collapsed), and `trace_truncated`.
- `cleanups_ran` (the runtime runs every cleanup before it reports), `cleanup_faults`, and `exit_code`.

`ms check [target] [--json] [--test] [--deny-warnings]` with no `--only` runs the type check, `fmt --check` and the lint rules, and with `--test` the tests, on one target (default `ms.toml`) and exits 1 when any step fails. Lint warnings do not fail the `lint` step unless `--deny-warnings` is passed. `--only types`, `--only lint` or `--only fmt` runs one step with that step's own options (`--fix`, `--watch`, `--std`, several inputs) and its own output.

- `--json` writes `target`, `ok`, and a `steps` array in that order. Each step has `name`, `status` (`passed`, `failed`, `skipped`), `exit_code`, `duration_ns`, and `result`, the command's own `--json` document unchanged. A step that cannot produce one carries `error`; a skipped step carries `reason`.
- `lint` and `test` are skipped when `types` fails; `fmt` always runs; the native test build runs only with `--test`.
- Without `--json`, each failed step prints its first eight findings to stderr.

Formatting results contain `files` and `diagnostics`, both arrays even when empty. Each file has `path` and `status`: `clean`, `needs_formatting`, or `error`. Files are deduplicated and ordered by displayed path. Drift is `MSF001`; selection and I/O errors are `MSF002`; parse and manifest diagnostics keep their codes. The command writes no source, returns 1 on any drift or error, and still reports other files. An empty selection succeeds.

Test results:

| Field | Meaning |
| --- | --- |
| `source_root` | Root for module-relative diagnostic paths and test names |
| `tests` | Planned tests in execution order, each with `index`, `name`, `status`, `duration_ns`, and optional `failure` text with its first source `position` |
| `summary` | `available` declaration count; `selected`, `passed`, `failed`, `skipped`, `not_run` counts; total `duration_ns` |
| `completed` | Whether the runner finished its plan (also true for listing or fail-fast) |
| `exit_code` | CLI exit status |
| `stdout` | Complete captured native stdout |
| `stdout_base64` | Replaces `stdout` (then empty) when bytes are not valid UTF-8 |
| `diagnostics` | Compile diagnostics, or execution, build, or report errors; empty on ordinary runs |
| `fixture_errors` | Optional file-level lifecycle failures with `file`, `phase`, `failure`, optional `position` |
| `reason` | Optional `fixture_error`, `fixture_abandoned`, `cancelled`, `listed`, `fail_fast`, `no_tests`, `no_match`, `compile_error`, `build_error`, `execution_error`, or `argument_error` |

- Test `status` is `passed`, `failed`, or `skipped`. Listing sets `listed: true` and leaves selected tests `not_run`; fail-fast leaves the rest `not_run`. Optional `repeat` and `shuffle_seed` describe order.
- If the process stops early, the active test is `incomplete` and later ones are `not_run`.
- Outcomes come from a separate result channel, so test output that looks like RUN/PASS/FAIL creates none. Stderr never enters the JSON.
- No test blocks: exit 0, `reason: "no_tests"`. Unmatched filter: exit 1, `reason: "no_match"`. Test failures exit 1; abrupt native exits keep their status with `completed: false`. `MST001` marks non-source execution, build, or report failures.

## Editor features

Install the [Manuscript VS Code extension](https://github.com/manuscript-lang/manuscript/tree/main/extensions/vscode#readme), then open your project folder. Put `ms` on `PATH` or set `manuscript.serverPath` to your compiler executable. After changing that setting, run **Manuscript: Restart language server**. The extension starts `ms lsp` for you; it is a protocol server, not an interactive terminal command. Other LSP clients can launch the same command over standard input/output.

Open a `.ms` file, hover over a name to see its type, use **Go to Definition** to follow it, and apply a diagnostic's quick fix when offered. Formatting uses the same rules as `ms fmt`, keeping editor and command-line edits consistent.

The language server provides incremental sync with validated UTF-16 ranges, diagnostics and lint codes, document and workspace symbols, semantic tokens, folding, inferred-local type hints, hover, definition and type-definition navigation, highlights, references, signature help, formatting, import organization, code actions, and rename.

- Completion follows the checker's lexical scope and member rules: visible parameters and locals, generic-bound operations, fields, collection and service methods, variant cases, named arguments, snippets (if the client supports them), standard and project auto-imports, and import paths. Used arguments, inaccessible opaque fields, and sibling-scope locals are excluded. An accepted auto-import adds an ordinary import.
- Completion keeps working while code is incomplete; checking, formatting, and builds never accept repaired source.
- References and rename cover declarations, uses, assignments, type annotations, imports, parameter labels, fields and constructors, and interface operations, including unopened modules. Rename checks the proposed snapshot, rejects identifiers that could capture, and cannot rename external declarations or malformed source.
- Standard-library definitions open read-only in VS Code with hover and navigation.
- VS Code hides inline type hints by default; hover still shows types. Set `editor.inlayHints.enabled` to `on` or `offUnlessPressed` under `[manuscript]` to show hints.

## Linting and formatting

Each lint rule is a **warning** or an **error**. `ms check --only lint` returns 1 when a source file fails checking or has an error finding, and 0 otherwise: warnings are printed (with a count) but do not fail the command. `--deny-warnings` makes warnings fail too, for CI. `--json` findings carry `severity` (`warning` or `error`); the language server reports warnings and errors with the matching LSP severity. `ms help <code>` prints a rule's severity. Run `ms check --only types` for correctness errors.

| Code | Severity | Finding |
| --- | --- | --- |
| MSL001 | warning | Trailing whitespace |
| MSL002 | warning | Missing final newline |
| MSL102 | warning | Unused import |
| MSL103 | warning | Unreachable statement |
| MSL106 | error | Capitalized match payload name that creates a fresh binding instead of matching a case. Use a helper or rename. See [payload patterns](../core-language/control-flow/pattern-matching.md#payload-patterns) |
| MSL107 | error | `match` nested inside another `match`, including inline callbacks. Use an early-exit binding, a trailing `?`, or a helper. See [flat match flow](../core-language/control-flow/pattern-matching.md#keep-match-flow-flat) |
| MSL108 | warning | `match` on a nullable with only a payload arm and `null`; narrow with `if x != null` or `x or fallback` |
| MSL109 | warning | `match` on a Result with only `ok` and `error` arms; use a trailing `?`, `if v := x`, or a Result method |
| MSL111 | error | `while true` loop in a module that imports `@std/concurrency/promise.ms` whose body neither waits nor exits; other promises cannot run and cancellation or a timeout cannot stop it. See [loops](../core-language/control-flow/loops.md#cancellation) |
| MSL112 | error | A function that calls itself on every path: no `return`, `?`, or fault leaves it before the recursive call, so it cannot finish. Add a base case. Only direct self-calls of module-level functions are found |
| MSL114 | error | A resource closed when its scope ends whose type has a zero-argument `flush` or `commit` returning a `Result` that nothing calls. Call the separate fallible operation, such as `x.flush()?`, before the scope ends so its result is handled. See [scopes](../core-language/cleanup/scopes.md) |
| MSL115 | warning | A promise dropped as soon as it is made, which cancels its work. Bind it and call `wait()`, or pass it to `wait_all`. `ms check --only lint --fix` appends `.wait()` where appropriate |
| MSL116 | warning | A function reaches an effect no `// ms: allow_effect` line permits. A function is pure unless a line above it, or in the file's header comment, permits what it reaches (`std.fs.read`, `std.fs.*`, `*.read`, `*`). A function's own lines can only tighten the header. `// ms: effect NAME` declares an effect and hides the body from callers. `main`, `test` and `fixture` are unrestricted. Converting a record to an interface, naming a function as a value and writing a closure charge the enclosing function. The message names the call path |
| MSL117 | warning | An integer literal interpolated into text, such as the `{4}` of `f"\\d{4}"`, which interpolates the number 4 instead of writing a regex quantifier. Drop the `f` so braces are plain, or write `\{4\}` |
| MSL118 | error | A `length()` of a string, list, map or set compared with zero, such as `xs.length() == 0`. Write `xs.is_empty()`, or `not xs.is_empty()` for `!= 0` and `> 0` in a condition. `ms check --only lint --fix` rewrites it |
| MSL121 | error | `var x = a` followed by `if c { x = b }`, where `a` is a literal or name and `c` does not read `x`. Write `x := if c { b } else { a }`. `ms check --only lint --fix` rewrites it |
| MSL123 | warning | `for i in 0..xs.length() { ... }` where `xs` is a List and the body only reads `xs[i]`. Write `for item in xs { ... }` |
| MSL124 | warning | A fresh list or total filled by a loop whose body is one `append` or `+=`. Write `map`, `filter` or `sum` |
| MSL125 | warning | `for x in xs { out.append(x) }` (or `x.clone()`). Write `out.extend(xs)` |
| MSL126 | error | `x := e` directly followed by `return x`. Write `return e` |
| MSL127 | error | `m[k.clone()] = m.get(k).get() - v`. Write `m[k] -= v` |
| MSL128 | error | A final `return ok()` in a `Void!` function, or `return` in a `Void` one, after other statements. The end of the body already returns it; delete the line |
| MSL130 | warning | A statement `result.get()` on a Result faults when the call fails. Write `call()?` where the function returns a Result (`main` can return `Void!`), or `void call()` to ignore the outcome |
| MSL131 | warning | `print(call())` where the call returns a Result prints the wrapper (`ok(2)`), not the value. Write `call()?` in a function that returns a Result, or `if value := call() { ... }` |
| MSL132 | warning | `xs.slice(a, b).get_or(fallback)` returns the fallback for any bad range, including an end past the length, with no error. Write `xs.slice(a, b)?`, or clamp the end with `min(end, xs.length())` first |
| MSL133 | warning | `mid := (lo + hi) // 2` compiles as `(lo + hi)` because `//` starts a comment, so the number after it is ignored. Int `/` already truncates: write `(lo + hi) / 2` |
| MSL134 | warning | `ys := xs.sort()` binds Void and `print(xs.reverse())` prints `void`: `sort` and `reverse` change the list in place and return nothing. Call them as statements, or use `sorted()` or `reversed()` for a new list |
| MSL135 | warning | `bytes.to_string()` renders `Bytes(104, 105)`, not the text: a WebSocket message, file or socket read holds bytes. Write `ok_or(bytes.decode_utf8(), Error("not UTF-8", kind: "EBADMSG"))?` for the text |
| MSL137 | warning | A file with more lines of code than `file_lines` (not blank, not only a `//` comment). Split it by responsibility |
| MSL138 | warning | A function or method longer than `function_lines`. Extract a helper for each step |
| MSL139 | warning | A function with more than `parameters` parameters. Group related ones into a record |
| MSL140 | warning | Control flow (`if`, loops, `match`, closures) nested deeper than `nesting_depth`. Return early, use `?`, or call a helper |
| MSL141 | warning | Cyclomatic complexity above `cyclomatic`: 1, plus one for each `if`, loop, `match` arm, `and`, `or` and `?` |
| MSL142 | warning | Cognitive complexity above `cognitive`: each `if`, loop and `match` costs 1 plus its nesting depth, each `else` and each run of `and`/`or` costs 1 |
| MSL143 | warning | `Ptr[Void]` or `ConstPtr[Void]` hides what a C pointer points at. Declare `extern type Name` and write `Ptr[Name]`; keep the `Void` form only for memory with no C type, allowed with `// ms: allow MSL143 <reason>`. `@std/` is linted only with `ms check --only lint --std` |
| MSL156 | warning | `5.to_uint8()` converts a literal at run time and returns an optional to unwrap. Give the binding the type, `x UInt8 := 5`; the literal takes it and is range-checked at compile time |
| MSL157 | warning | `LINES.lines()` or `"a,b".split(",")` on fixed text splits it every time it runs. Write a List or Map `const`. Files named `*_test.ms` and `test` blocks are skipped by MSL156 to MSL158 |
| MSL158 | warning | An unexported function whose whole body is one call that passes its parameters on unchanged, in order. Call the target directly, or give the wrapper work of its own |
| MSL159 | error | A word that a `[[lint.banned]]` table lists, in code, text or comments. Off without that table |
| MSL160 | warning | A `// Internal:` comment line. Write the helper unexported and describe what it does |
| MSL149 | warning | `= null` on a `T?` parameter or field is redundant: it is null when no value is given. `ms fmt`-style fix removes it |
| MSL162 | warning | A `UInt8` compared or appended as a number where a character is meant: `c == 34`, `c.to_int() == 34`, `out.append(34)`; the fix writes `b'"'` |
| MSL163 | warning | `shared(x)` wrapping a plain scalar (`Int`, `Bool`, `Float`, etc.); scalars already copy in registers, so use the value directly |
| MSL161 | warning | A `match` statement whose every arm is `return value` is `return match x { A => value }`; the fix rewrites it |
| MSL173 | warning | A redundant numeric conversion: converting a value to its own type (`x.to_int()` on an `Int`), widening and converting back (`b.to_int().to_uint8_wrapping()`), or widening just to compare or mask against a literal or a value of the same type (`a.to_int() == b.to_int()`, `b.to_uint64() == 255`) |
| MSL154 | warning | A project with more than `project_lines` lines of code across its checked modules |
| MSL155 | error | A `[lint.rules]` entry that names no rule, or a `// ms: allow <code>` comment with no reason |

### Configure lint in ms.toml

Everything below is optional. Size and complexity limits are off until `[lint.limits]` sets them; each takes a whole number of at least 1.

```toml
[lint]
deny_warnings = true       # same as --deny-warnings

[lint.rules]               # "off", "warning" or "error"
MSL124 = "off"
MSL141 = "error"

[[lint.banned]]            # words no source or comment may contain (MSL152)
words = ["golang", "goroutine"]
message = "say what the code does"

[lint.limits]
project_lines  = 50000
file_lines     = 600
function_lines = 60
parameters     = 5
nesting_depth  = 3
cyclomatic     = 10
cognitive      = 15
```

- A rule set `"off"` reports nothing; `"warning"` and `"error"` replace its severity. A code that is no rule is MSL155. Settings apply to every `.ms` file of the project, and to `@std` only under `--std`, where the named project's settings apply to the bundled modules too.
- To allow one finding, write `// ms: allow MSL138 <reason>` in the comment block directly above the line it points at (the `fn` line for a function). The reason is required. There is no file-wide or project-wide allowance, and the file and project limits can only be changed in `ms.toml`.
- Each `[[lint.banned]]` table lists `words` and one `message`, the advice the finding prints. A word matches without regard to case, alone or as a plural (`goroutine` finds `Goroutines`), and inside `snake_case` and `CamelCase` names (`goroutine_pool`, `GoroutinePool`), but not as part of a longer word. Write the table again for another message. A project sets its own list; with none, MSL152 reports nothing. This repository lints the bundled standard library through `tools/stdlib-lint/ms.toml`, which carries its list.
- Limits count lines of code, not blank lines or lines holding only a `//` comment.

Whitespace warnings exclude text-literal payloads. Whitespace deletion fixes are withheld while lexical boundaries are invalid or incomplete.

Implicit imports (such as `List` for list literals) count as uses. Unused-import and whitespace fixes are editor actions; initializers with possible effects are never silently removed.

`ms fmt` formats files, directories, and manifests (`--check` reports drift without rewriting, `--drop-labels` removes redundant call labels). See [formatting](source/formatting.md) for the complete formatter contract.

## Debugging

Native builds keep frame pointers and DWARF line tables, so faults report source frames and external tools such as `perf` can attribute samples; see [native debugging](debugging/debugger-integration.md).
