---
name: repository-maintenance
description: Maintain Manuscript's repository: layering and cleanup, dependencies, pins, CI and CI time, releases, licenses, platform parity, and the skill catalog.
---

# Repository maintenance

Chinmay's words: "organize the code better for maintainability... think in layers, not large monoliths"; "no new dependencies without asking, never GPL or LGPL"; "we're not going to do paid runners"; "Linux, macOS and Windows stay at parity"; "replace scripts with Manuscript files run with `ms run`." Read [architecture](../../documentation/contributing/architecture.md), [maintenance](../../documentation/contributing/maintenance.md) and the [repository wiki](../../design/wiki/repository/index.md).

- **Layers.** Respect the dependency edges in `src/layers.txt` (`ms_lint`) and the `make repo-check` invariants. A move updates `cmake/targets/`, embedded stdlib inputs, release filters, docs and tests. Remove duplicated traversal, queries, serialization and forwarding, not only layout; add a layer only for a concrete contract. Repository tools are `tools/*.ms` programs; only pre-`ms` bootstrap stays in `cmake/`.
- **Dependencies and pins.** Never add a third-party library without asking; prefer the C standard library; no GPL or LGPL. Use the pinned `.node-version`, `.msversion`, `toolchain/*.lock` and Makefile commands; standalone behavior cannot rely on host tools. After third-party changes run `make licenses` and `make licenses-check`. Close Dependabot PRs.
- **Platform parity.** Never skip, gate or no-op a test per platform. PRs run Linux only; dispatch `ci.yml` with `platforms: all` for platform-sensitive changes.
- **CI shape.** Per Linux arch: `ctest` (C unit tests), `lint`, `format-check`, `e2e-check`, `repo-check`, `docs-check`, `conform`, `count-check` (`dist-smoke` on `main` and manual runs). `.github/workflows/dist.yml` builds the six targets with the `release` preset (Linux in manylinux_2_28 for the glibc 2.28 floor), packages with `packaging/dist.cmake` and runs `dist-smoke`; `release.yml` publishes them with the agent skill. Keep packaging as parallel jobs. No merge queue: `main` may break briefly, and a red `main` gets a fix thread at once.
- **Checks.** `make verify` is the routine gate; `make verify-full` adds `conform`, `book-check`, `dist-check` (native input moves need `make dist-check`). Report concrete evidence and limits.
- **Repository hygiene.** Keep guides and site inputs apart from ignored books, caches and releases; do not restore tracked generated HTML; keep agent-bench transcripts out of git and never mix `bench/perf/` with `bench/agent/` results.
- **Skills.** Each skill has `SKILL.md` with `name` and `description`, matches its folder, and is routed from AGENTS.md with both discovery links; skills hold his recurring instructions, not one-off tasks ([catalog](../README.md#maintain-the-catalog)).

## CI time

Read [the CI budget](../../design/wiki/repository/pull-request-ci-has-a-ten-minute-budget.md): two Linux jobs, each under 600 s. Measure from the latest PR run's step times and slowest tests, then profile one slow test. Remove redundant work (share a checker session, build once, cache setup, drop what another test covers) before shrinking an input. Keep IR verification on in PR CI; never skip, shard or move a test to `main` to meet the budget. Show before/after from CI runs and list every cut in the PR body.

Follow [standing project rules](../../design/wiki/repository/standing-project-rules-from-the-owner.md).
