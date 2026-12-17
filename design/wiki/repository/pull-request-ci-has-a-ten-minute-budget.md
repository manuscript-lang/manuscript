[Wiki](../index.md) › [Repository maintenance](index.md)

# Pull request CI has a ten-minute budget

Decision (Chinmay, 2026-11-14): each PR job finishes in under 10 minutes on current runners (no larger runners), and a new test fits the budget or something else is cut. Meet it by removing redundant work (one build, shared sessions, work another test does), not by shrinking inputs or dropping coverage. See [CI time](../../../skills/repository-maintenance/SKILL.md#ci-time).

- Two jobs per PR, one per Linux arch, each building `cmake --preset ci` and running `ctest`, `lint`, `repo-check`, `docs-check`, `conform`, `count-check` (`.github/workflows/ci.yml`; `dist-smoke` runs on `main` and manual runs). No sharding (2026-11-17), no extra runners, no per-arch or per-platform skipping.
- The `Time budget` job fails a PR whose `linux-*` job ran over 600 s, and `Platform checks` requires it. Never raise 600 s. Re-run the over-budget job itself, not just `Time budget`.
- Runner noise is large (438 s and 624 s for the same code, every step about 45% slower). Compare an unrelated test's time across runs before cutting coverage: a uniform slowdown is the runner.
- Caches: a PR cache is visible to that PR only, so `warm-c-caches.yml` rebuilds caches after each push to `main`. Ninja reruns ExternalProject commands without its command log even when stamps were restored. Only the main push warmer saves finished OpenSSL and curl products. Linux PR jobs verify each libc independently and build from source on a mismatch (check with `cmake -P cmake/tests/TlsProducts.cmake`).
- `${{ cond && '' || x }}` always yields `x` (empty string is falsy); write `${{ !cond && x || '' }}`.
- A new test is cheap or replaces another: none over 2 s without reason, no per-position loops over a whole file (sample), no spawning `ms` where an in-process call works, nothing the conformance corpus covers. For a slow CLI test, callgrind one spawn first.
- Read IR size per function before LLVM flags (`ms test` binaries built the whole `Error` per table row until it was built once).
- Look for work done once per file that one session does once per project: `repo-check` lints each project by `ms.toml` in one session and runs fmt, lint and syntax across up to 8 processors (83 s to 15 s).
- No ms1 step runs in CI (2026-12-07); run `ms run tools/ms1/scripts/selfhost-check.ms` by hand before changing ms1 code generation.
- `tools/conform-run.ms` runs as many fixtures at once as logical CPUs, at most 8; on a 4-core box use `--jobs 4` before blaming a slow fixture. `tools/conform/batch.ms` builds up to 12 plain-pass fixtures per `ms test` and counts one only when its slice equals its recording, so every fixture is still judged on its own (221 s to 148 s).
- Measure per step from the run's job steps (`gh api repos/<repo>/actions/runs/<id>/jobs`), then time each command locally with a wrapper `MS` script that logs every spawn. 2026-12-11 amd64 steps (651 to 756 s): conform 297, ctest 98, repo-check 95, count-check 52. Cuts: `repo-check` lints the bundled std with `ms check --only lint --std src/stdlib/bytes.ms`, one input (`--std` re-checks all of std per input, so naming the directory took 97 s); the `ci` ctest preset runs 4 tests at once (89 s to 32 s); `count-check` runs its fixtures on one worker per processor; a build measures the cache only when `<gen>/size` says it may be over `MS_CACHE_MAX_MB` (before, every build stat-walked all ~27k entries, about 45 ms each).
- For independent check fixtures, `ms check --each` shares the standard library load. Only matching rows count. A stalled batch proves nothing. Stop batching on that worker and replay the remaining fixtures with their own watchdogs.
- Conform's Release `run` replay costs about 100 s because each program is compiled from scratch (per-file CGUs of one program rarely match another's: 18 of 82 shared for two http fixtures) and the http/tls ones take 10 CPU s each. A lock so processes would not compile the same object gave nothing; the cost is per program, not duplicated.

Apply when: adding or changing a test, a CI step or a workflow.
Evidence: `.github/workflows/ci.yml`, [AGENTS.md](../../../AGENTS.md), `tools/conform/batch.ms`.
Verify: the latest PR run shows both Linux jobs under 600 s and a passing `Time budget`.
