# Repository guidance

Manuscript is a statically typed, natively compiled language implemented in C (`src/`). Vision ([VISION.md](VISION.md)): fast (to compile and run) and safe, with deterministic tooling that helps agents write correct, fast programs.

## Repository layout

- **The C compiler in `src/` is THE compiler.** `tools/ms1/` is an experimental self-hosted compiler and benchmark workload; default all compiler, runtime, and stdlib work to C, port proven ms1 ideas back to C, and touch `tools/ms1/` only when a task names it ([tools/ms1/README.md](tools/ms1/README.md)).
- `src/` layers: `base`, `abi`, `runtime`, `compiler/{syntax,project,check,modcache,own,lower,mir,mirdata,mirpass,opt,llvm,emit,emit_cl,link}`, `tooling`, `lsp`, `driver`, `cli`. Includes cross layers only downward (`src/layers.txt`, enforced by `ms_lint`). C files are capped at 1000 lines.
- `src/stdlib/*.ms` is embedded by the C build; `tests/` holds conformance fixtures; `.msversion` holds the release version.
- Use `ms search <name or words>` to look up stdlib APIs before reading files or guessing signatures.

## Fast inner loop and verification

- **Build:** `cmake --preset ci && cmake --build --preset ci` (or `make build`; clang + Ninja).
- **Iterate fast:** run targeted checks first — `ctest --preset ci -R <pattern>` for C unit tests, `ms run tools/conform-run.ms -- <fixture>` for a single fixture (add `--record` when updating expected output), and `cmake --build --preset ci --target format` followed by `--target lint`.
- **Memory & lifetime bugs:** build `cmake --preset stats` and run `make leak-check`, `make cancel-sweep`, or `MS_ALLOC_LIBC=1` under `valgrind`.
- **Performance work:** always measure on `cmake --preset release && cmake --build --preset release` (never `ci`/Debug). Profile with `valgrind --tool=callgrind` and medians of repeated runs against checked C, Rust, or Go with matched algorithms, data layout, and concurrency (Python is for correctness only). In `bench/perf/`, add a dated section with revision and machine rather than editing old numbers; never commit `bench/agent/` transcripts or quote first-build rates.
- **Before opening a PR:** run checks matching the change — `ctest --preset ci`, `format-check`, `lint`, `make repo-check`, and `make conform` for behavior changes (`make verify` is the routine gate; `make verify-full` adds `conform`, `book-check`, and `dist-check`).

## Core rules

- **Latest user direction wins.** Verify current behavior against source and tests, never historical proposals or past reports.
- **Root-cause fixes only.** Fix the general layer; never special-case a name, op shape, benchmark, test, or fixture ([rule](design/wiki/repository/fixes-address-the-root-cause-not-a-name-or-shape.md)). Temporary workarounds get an issue naming their removal condition and are deleted once fixed on `main`.
- **Self-review in the same thread.** Before opening a PR, read your full `git diff` directly in the current thread — do **not** spin up a separate subagent for review. Check for guessed limits or depth caps, special cases, logic duplicated across LLVM and Cranelift, raw `malloc`/`free`, skipped or frozen tests, leaks, and files over 1000 lines. Fix what you find and note it in Testing.
- **PRs and issues.** Follow [create-pr](skills/create-pr/SKILL.md): four-section body (`Problem`, `Proposed change`, `Alternatives considered`, `Testing`), open ready for review (never a draft), and enable squash auto-merge. One problem per PR: batch tightly coupled changes, stack independent follow-ups instead of waiting on CI, and search open PRs/issues first. Add `in progress` when fixing an issue, remove it on merge, and verify the issue closes.
- **Design changes and proposals.** Ask the owner before changing user-visible language syntax, semantics, memory model, or breaking stdlib/CLI contracts; write a concise proposal in `design/proposals/` shipped in its implementing PR ([language-design](skills/language-design/SKILL.md#writing-a-proposal)) and keep held PRs unmerged with auto-merge off until approved. Internal refactors and compiler passes do **not** need a proposal — document the design and alternatives in the PR body.
- **Platform parity & CI budget.** Linux, macOS, and Windows stay at parity; never skip, gate, or no-op a test per platform without owner approval. PRs run Linux only (`linux-amd64`, `linux-arm64`), so dispatch `.github/workflows/ci.yml` (`platforms: all`) on the branch for platform-sensitive changes. Both Linux jobs must finish under 600 s without sharding or dropping coverage ([CI budget](design/wiki/repository/pull-request-ci-has-a-ten-minute-budget.md)).
- **Style & standing owner rules.** Keep `match` flat with early returns, `?`, or small helpers (`MSL107`, enforced by `make repo-check`; [guide](documentation/core-language/control-flow/pattern-matching.md#keep-match-flow-flat)). Standing owner decisions (dependencies, memory model, stdlib policy) live in [standing project rules](design/wiki/repository/standing-project-rules-from-the-owner.md).

## Targeted references (read on demand)

Read only the checklist or skill matching your task — do not pre-read the whole catalog.

- **Surface checklists:** [compiler](design/wiki/compiler/compiler-change-checklist.md), [runtime & stdlib](design/wiki/runtime/runtime-and-stdlib-change-checklist.md), [tooling & docs](design/wiki/tooling-and-docs/tooling-change-checklist.md), and [architecture](documentation/contributing/architecture.md) when crossing layers.
- **Wiki:** [design/wiki/index.md](design/wiki/index.md) holds non-obvious constraints and failure mechanisms. Update the closest page in the same change only when you hit a durable decision or failure that future sessions would otherwise repeat ([protocol](design/wiki/README.md)).

| Task or affected surface | Read |
| --- | --- |
| Routine change or review workflow | [manuscript-change](skills/manuscript-change/SKILL.md) |
| Simplification, duplicated behavior, or cleanup | [simplify](skills/simplify/SKILL.md) |
| Syntax, types, semantics, design taste, proposals | [language-design](skills/language-design/SKILL.md) |
| Tutorials, reference docs, Hugo book, landing page | [documentation](skills/documentation/SKILL.md) |
| Layers, dependencies, pins, CI time, releases | [repository-maintenance](skills/repository-maintenance/SKILL.md) |
| Opening/updating a PR, filing/fixing an issue | [create-pr](skills/create-pr/SKILL.md) |
| Bug bash / hardening | [bug-bash](skills/bug-bash/SKILL.md) |
| Perf bash / benchmarks | [perf-bash](skills/perf-bash/SKILL.md) |

Shared skills live in `skills/` (`.agents/skills/` and `.claude/skills/` link to them; keep links aligned per [skills/README.md](skills/README.md)). `AGENTS.md` is the sole guidance source (`CLAUDE.md` holds only `@AGENTS.md`).
