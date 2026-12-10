---
name: repository-maintenance
description: Organize or maintain Manuscript packages, shared guidance, embedded inputs, tool/version pins, CI, licenses, and standalone releases.
---

# Repository maintenance

Use for cleanup, package moves, pins (`.node-version`, `.msversion`), CI/releases, or the skill catalog. Read [architecture](../../documentation/contributing/architecture.md), [maintenance](../../documentation/contributing/maintenance.md), and [lessons](../../design/wiki/repository/index.md).

- Simplify duplicated traversal, queries, serialization, forwarding, and CLI paths as well as layout. Name the work removed; add a layer only for a concrete contract.
- Respect layer ownership and dependency edges (see [architecture](../../documentation/contributing/architecture.md)) and the `make repo-check` invariants (`tools/repo-check.ms`).
- Moves update the CMake target files in `cmake/targets/`, embedded stdlib inputs, release filters, docs, and tests (`ms_lint` enforces the layer includes in `src/layers.txt`).
- Use pinned `.node-version`, tool manifests (`cmake/toolchain/*.lock`), and Makefile commands. Standalone behavior cannot rely on host tools. Publish caches only after complete archive validation, with no partial ready state.
- After third-party changes run `make licenses` and `make licenses-check`. Update generated outputs through their owner.
- Keep guides/site inputs separate from ignored books, caches, SDKs, coverage, and releases; do not restore tracked generated website HTML.
- Catalog edits follow [skill maintenance](../README.md#maintain-the-catalog): one AGENTS.md entry, shared skills, matching discovery links, evidence-backed wiki pages. Remove unused collection installers/metadata alongside their skills.
- Each CI job pays setup, so prefer few balanced jobs, but keep packaging as parallel jobs (a combined job was slower on 4-core runners). Every PR enables squash auto-merge; do not hold work for owner review.
- `bench/perf/` is the performance benchmark (stdlib ns/op and pure-Manuscript programs against other implementations); never mix its results with agent-bench. `bench/agent/` is the agent benchmark: it measures how well agents solve the same challenges in TypeScript, Go, Rust, and Manuscript (hidden tests, tokens, turns, time, cost). Keep its transcripts out of git; see its README.
- CI runs `ctest`, `lint`, `repo-check`, `docs-check`, `conform`, and `count-check` per Linux arch (`dist-smoke` runs on `main` and manual dispatches); `.github/workflows/dist.yml` builds the six targets with the `release` preset (Linux inside manylinux_2_28 for the glibc 2.28 floor), packages them with the CMake `dist` target (`cmake/MsPackage.cmake`; locally `make dist` uses the `ci` preset) and runs `dist-smoke`, and `release.yml` publishes them together with the agent skill (`cmake/toolchain/package-skill.sh` packs `extensions/agent-skill/`).
- Run applicable Makefile checks: `make verify` is the fast gate; `make verify-full` adds `conform`, `removed-check`, `book-check`, and `dist-check`. Native input moves need `make dist-check`.
- Report concrete check/publication evidence and limitations. Use [manuscript-change](../manuscript-change/SKILL.md#record-durable-lessons) for durable lessons, distinguishing current decisions from historical outcomes.
- No merge queue: `main` may break briefly so PRs merge fast; a red `main` gets a fix thread at once. Split shared files by area so parallel PRs do not conflict, check in no scaffolding `.ms` files, and close Dependabot PRs. See [standing rules](../../design/wiki/repository/standing-project-rules-from-the-owner.md).

## CI time

Read [the CI budget](../../design/wiki/repository/pull-request-ci-has-a-ten-minute-budget.md): two Linux jobs, each under 600 s. Measure from the latest PR run's step times and slowest-tests list, then profile one slow test. Remove redundant work (share a checker session, build once, cache setup, drop work another test covers) before shrinking an input. Keep IR verification on in PR CI, and never skip, shard or gate a test per platform or move it to `main` to meet the budget. Show before/after from CI runs and list every cut in the PR body with what it no longer covers.
