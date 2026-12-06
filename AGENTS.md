# Repository guidance

Manuscript is a statically typed, natively compiled language implemented in C (`src/`). The earlier Rust implementation was deleted (`660429d4` in git history). Source `.mn` files are parsed, checked, and compiled to native executables.

## Start each session

- Before implementing or reviewing a change, read [manuscript-change](skills/manuscript-change/SKILL.md), the task-selected workflow skill below, and the matching [wiki](design/wiki/index.md) domain pages. Read [VISION.md](VISION.md) when shaping design direction, [architecture](documentation/contributing/architecture.md) when crossing layers, and [development checks](documentation/contributing/development.md) when running builds or tests; do not load the whole catalog for routine tasks.
- Apply [language-design](skills/language-design/SKILL.md) (including its taste rules) for language, standard-library, runtime, compiler, or tooling design choices.
- The user's latest explicit direction and current canonical design take precedence over remembered preferences. Historical proposals and assistant completion reports do not establish current behavior; verify against source, tests, and canonical guides.
- Update [design/wiki/](design/wiki/index.md) in the same change whenever a correction, user decision, or verified failure would change future work ([protocol](design/wiki/README.md)): edit the closest page, keep it short, and delete superseded advice.
- Find code and standard-library APIs with `mn search <name or words>` before reading files or guessing signatures; `mn search <module>` or `<module>.<Name>` shows a page. `curl -fsSL https://manuscript-lang.github.io/manuscript/install-skill.sh | sh` installs the agent skill (`extensions/agent-skill`).

## Workflow skills

Domain checklists live in the wiki: read the [compiler](design/wiki/compiler/compiler-change-checklist.md), [runtime and stdlib](design/wiki/runtime/runtime-and-stdlib-change-checklist.md), and [tooling](design/wiki/tooling-and-docs/tooling-change-checklist.md) checklists for the surfaces you touch.

| Task or affected surface | Read |
| --- | --- |
| Simplification, duplicated behavior, unnecessary work, or hard-to-follow layers | [simplify](skills/simplify/SKILL.md), then the affected wiki checklists |
| Syntax, types, calls, imports, interfaces, language semantics | [language-design](skills/language-design/SKILL.md) |
| Tutorials, exact rules, generated API reference, Hugo book/publication, docs revamps, landing page, onboarding | [documentation](skills/documentation/SKILL.md) |
| Package organization, dependency policy, pins, CI, releases, repository cleanup | [repository-maintenance](skills/repository-maintenance/SKILL.md) |
| Writing or revising a design proposal | [author-proposal](skills/author-proposal/SKILL.md) |
| Opening or updating a pull request | [create-pr](skills/create-pr/SKILL.md) |
| Filing or rewriting an issue | [create-issue](skills/create-issue/SKILL.md) |
| Adding or revising a benchmark and its Rust, Go and C ports | [add-benchmark](skills/add-benchmark/SKILL.md) |
| Slow CI, a `Time budget` warning, adding a test | [ci-time](skills/ci-time/SKILL.md) |
| Fixing a GitHub issue | [fix-issue](skills/fix-issue/SKILL.md) |
| "Bug bash" of an area | [bug-bash](skills/bug-bash/SKILL.md), then the affected wiki checklists |
| "Perf bash", perf gaps and perf issues | [perf-bash](skills/perf-bash/SKILL.md) |

## Repository layout

- Manuscript is implemented in C under `src/`, layered `base`, `abi`, `runtime`, `compiler/{syntax,project,natives,check,own,lower,mir,opt,llvm,emit,emit_cl,link}`, `tooling`, `lsp`, `cli`; includes cross layers only downward as `src/layers.txt` lists and `src/lint/` (`ms_lint`) enforces. Read [src/README.md](src/README.md) for the build (`make build`, or `cmake --preset ci && cmake --build --preset ci`; clang and Ninja) and conformance target. Lint caps every C file at 1000 lines. Fixtures are recorded from C `ms` (`mn run tools/conform-run.mn -- --record`); `git show 660429d4:<path>` reads deleted Rust history.
- Source spelling: Manuscript sources are `*.mn` with `mn.toml` manifests, `// mn:` directives and the `mn` command. The C compiler is the frozen bootstrap seed and reads only the older spelling, so every `make <target>` first writes a generated copy of the tree in that spelling to `.artifacts/stage0/` (`cmake/Stage0Tree.cmake`, exact in both directions; `make stage0-check` proves it), runs the C build and the C-driven checks there, and carries rewritten files back. The seed ships no new `.c`/`.h`; `GNUmakefile` is the entry point and `Makefile` runs inside the copy. Never write both spellings in one file (the check fails); to name the older spelling in prose, describe it in words. The first self-hosted stage is built from `make seed` (`compiler/` with only the names the C compiler reads changed), then `make bootstrap` runs ms1, ms2 and ms3 on the real `.mn` sources ([wiki](design/wiki/repository/the-c-compiler-builds-a-generated-copy-of-the-tree.md)).
- Standard-library declarations live in `src/stdlib/` (`*.mn`) and are embedded by the C build. Conformance fixtures live in `tests/`; `.msversion` holds the release version.
- Performance and agent evidence live in `bench/perf/` and `bench/agent/`. `bench/perf/` commits dated result pages naming revision and machine; rerun and add a dated section rather than editing old numbers. Agent-benchmark transcripts/results are not committed; documents may claim only that pass rates match Go, Rust, and TypeScript (never quote first-build rates).

## Shared guidance and checks

- Standing owner rules live once in [standing project rules](design/wiki/repository/standing-project-rules-from-the-owner.md) (no new dependencies without asking, no GPL/LGPL, speed as fast as C with general passes, checked-C benchmarks, specific errors, in-process LLVM + Cranelift Debug + child `lld`, PR auto-merge, platform parity, workarounds, Manuscript first, one-owner memory model, glibc 2.28 floor, minimal cross-thread state, no language-comparison tables).
- Every PR (including agent-harness PRs): follow [create-pr](skills/create-pr/SKILL.md), use its four-section body (Problem, Proposed change, Alternatives considered, Testing), open ready for review, and enable squash auto-merge. One problem per PR: combine tightly coupled stages into one PR, and stack independent follow-ups when waiting on CI. Search open PRs and issues first so work is not duplicated.
- Before any cross-package restructure or new representation/layer/pass, write a proposal in `design/proposals/` (80–150 lines) with [author-proposal](skills/author-proposal/SKILL.md), validate it, and have an independent skeptical reviewer subagent challenge the evidence and do-nothing case before implementing. Ship the proposal in its implementing PR, never as a proposal-only PR. Ask the owner before changing language or user-visible behavior; keep held PRs unmerged with auto-merge off until released.
- Perf benchmarks: keep Manuscript, Rust, Go, and C versions matched in algorithm, data layout, and concurrency; prefer realistic workloads over single-primitive stress probes; compare speed only with Rust, C, or Go (Python is for correctness only); use many runs (median) or `valgrind --tool=callgrind`.
- Root-cause fixes only: never special-case a name, op shape, benchmark, test, or fixture ([rule](design/wiki/repository/fixes-address-the-root-cause-not-a-name-or-shape.md)). Do not consult other models for decisions or reviews; bring choices to the owner.
- Issues: add the `in progress` label before fixing, remove it on merge, and verify every fixed issue closes ([fix-issue](skills/fix-issue/SKILL.md)). Workarounds get an issue naming the removal condition and are deleted once fixed on `main`.
- Platform parity: Linux, macOS, and Windows stay at parity. Never skip, gate, or no-op a test on a platform without owner approval. PRs run Linux only while `main` runs all six platforms, so dispatch `.github/workflows/ci.yml` (`platforms: all`) on the branch for platform-sensitive changes.
- PR CI budget (strict): two Linux jobs (`linux-amd64`, `linux-arm64`) in `.github/workflows/ci.yml` build `cmake --preset ci` and run `ctest`, `lint`, `repo-check`, `docs-check`, `conform`, and `count-check` under 600 s (`Time budget` fails over 600 s; `dist-smoke` runs on `main` and manual dispatches). No sharding or skipping; new tests must fit by cutting redundant work, not shrinking inputs ([ci-time](skills/ci-time/SKILL.md), [budget details](design/wiki/repository/pull-request-ci-has-a-ten-minute-budget.md)).
- Fault exit statuses are C-style (`MS_EXIT_ABORT` 134, 139 for stack overflow / OOM; `src/abi/fault.h`). Never write literal `67` in code, tests, or docs.
- Nested `match` is an anti-pattern (`make repo-check` enforces MSL107 in source and Markdown fences). Keep flows flat with early returns, `?`, or small helpers ([flat match flow](documentation/core-language/control-flow/pattern-matching.md#keep-match-flow-flat)).
- Shared skills live in `skills/` (`.agents/skills/` and `.claude/skills/` link to them); keep discovery links synchronized. `AGENTS.md` is the sole guidance source (`CLAUDE.md` holds only `@AGENTS.md`). [skills/README.md](skills/README.md) documents catalog upkeep.
- Run checks matching the change: C changes add `ctest --preset ci` and `cmake --build --preset ci --target lint`; behavior changes add `conform`. `make verify` is the routine gate; `make verify-full` adds `conform`, `removed-check`, `book-check`, and `dist-check`.
