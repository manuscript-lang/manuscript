[Wiki](../index.md) › [Repository maintenance](index.md)

# Pull request CI has a ten-minute budget

Decision (Chinmay, 2026-11-14): each PR job finishes in under 10 minutes on current runners (no larger runners), and a new test fits the budget or something else is cut. Meet it by removing redundant work (one build, shared sessions, work another test does), not by shrinking inputs or dropping coverage. See [CI time](../../../skills/repository-maintenance/SKILL.md#ci-time).

- Two jobs per PR, one per Linux arch, each building `cmake --preset ci` and running `ctest`, `lint`, `repo-check`, `docs-check`, `conform`, `count-check` (`.github/workflows/ci.yml`; `dist-smoke` runs on `main` and manual runs). No sharding (2026-11-17), no extra runners, no per-arch or per-platform skipping.
- The `Time budget` job fails a PR whose `linux-*` job ran over 600 s, and `Platform checks` requires it. Never raise 600 s. Re-run the over-budget job itself, not just `Time budget`.
- Runner noise is large (438 s and 624 s for the same code, every step about 45% slower). Compare an unrelated test's time across runs before cutting coverage: a uniform slowdown is the runner.
- Caches: a PR cache is visible to that PR only, so `warm-c-caches.yml` rebuilds caches after each push to `main`.
- `${{ cond && '' || x }}` always yields `x` (empty string is falsy); write `${{ !cond && x || '' }}`.
- A new test is cheap or replaces another: none over 2 s without reason, no per-position loops over a whole file (sample), no spawning `ms` where an in-process call works, nothing the conformance corpus covers. For a slow CLI test, callgrind one spawn first (a slow `ms map --view review` test was a quadratic effect scan).
- Read IR size per function before LLVM flags (`ms test` binaries built the whole `Error` per table row until it was built once).
- Look for work done once per file that one session does once per project: `repo-check` lints each project by `ms.toml` in one session and runs fmt, lint and syntax across up to 8 processors (83 s to 15 s).
- No ms1 step runs in CI (2026-12-07); run `ms run tools/ms1/scripts/selfhost-check.ms` by hand before changing ms1 code generation.
- `tools/conform-run.ms` runs as many fixtures at once as logical CPUs, at most 8; on a 4-core box use `--jobs 4` before blaming a slow fixture. `tools/conform/batch.ms` builds up to 12 plain-pass fixtures per `ms test` and counts one only when its slice equals its recording, so every fixture is still judged on its own (221 s to 148 s).

Apply when: adding or changing a test, a CI step or a workflow.
Evidence: `.github/workflows/ci.yml`, [AGENTS.md](../../../AGENTS.md), `tools/conform/batch.ms`.
Verify: the latest PR run shows both Linux jobs under 600 s and a passing `Time budget`.
