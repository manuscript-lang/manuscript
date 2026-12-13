[Wiki](../index.md) › [Repository maintenance](index.md)

# Standing project rules from the owner

Decision (Chinmay): these apply to every PR and thread.

**Vision.** Above all fast (to compile and to run) and safe ([VISION.md](../../../VISION.md)). Natural code is as fast as C with no hand-tuning, through better data structures and general passes (fusion, jump threading), never hacks or per-shape tweaks. Benchmarks compare against checked C (overflow and bounds checks on). Scheduler and web-server paths stay extremely fast ([data-oriented perf](../benchmarks-and-performance/perf-work-follows-data-oriented-design-and-removes-caches.md)). Question archaic designs: update `type` fields in place, prefer stack over heap.

**Design.**
- The C compiler in `src/` is THE compiler. `tools/ms1/` is an experimental side project and benchmark workload: default all work to C, port proven ms1 ideas back, change ms1 only when a task names it (Chinmay, 2026-12-07).
- Manuscript first: behavior goes in stdlib `.ms`; C keeps small, general runtime primitives. Stdlib externs live in internal modules with no `...` stubs; types carry methods, not getter functions. Go parity means the same outcome in idiomatic Manuscript, not a 1:1 API.
- Memory: one owner per value, no implicit copies, borrow by default, `.clone()` the only copy, scalars always copy; `Shared[T Clonable]` (`@std/shared.ms`, 2026-12-12) is the one counted type, with copy-on-write `edit()` and no `Closeable` resources ([references](../../../documentation/core-language/types/references.md), [signature modes](../language/a-signature-states-how-each-parameter-is-treated.md)).
- Threads: minimal cross-thread state, no complex locking; only a few things cross a thread boundary.
- Errors are specific: name the failing value, place and expected form. Narrow an optional with `v != null`, not `if v := x`.
- No language-comparison tables in docs, wiki, READMEs or proposals; give idiom guidance as prose. Dated `bench/` result pages stay.
- Prefer hardening and polish over new features; a new module gets a fuzz pass ([bug-bash](../../../skills/bug-bash/SKILL.md)).

**Dependencies and toolchain.**
- Never add a third-party library without asking. Prefer the C standard library. Never link LGPL or GPL (programs link statically; libidn2 was rejected). curl stays. libuv stays as the cross-OS runtime foundation — eliminate only awkward secondary loops/threads/timers, not libuv itself (2026-12-12).
- Batteries-included stdlib stays OOTB and tested in PR CI (shrink in place rather than externalizing); replace `MsShapeTable` only if a replacement is faster and shrinks code without binary-size bloat (2026-12-12).
- In-process LLVM is the Release backend (`src/compiler/emit/`); Cranelift (`src/compiler/emit_cl/`) is the always-available Debug backend. `lld` stays a child process.
- Linux binaries need only libc and libm, static against glibc 2.28 stubs; static musl only with `--static` ([details](../runtime/linux-programs-link-glibc-unless-static-is-asked.md)).

**Process.**
- PRs: ready for review, never drafts, squash auto-merge on; the owner does not review ([create-pr](../../../skills/create-pr/SKILL.md#merging)). Stack PRs on the open branch instead of waiting on CI.
- Self-review the full diff before opening, ideally with an independent reviewer subagent that has not seen your reasoning: guessed limits, special cases, duplicated backend logic, raw `malloc`/`free`, frozen or skipped tests, leaks, files over 1000 lines. Report findings in the PR body (2026-12-03).
- Root-cause fixes only ([rule](fixes-address-the-root-cause-not-a-name-or-shape.md)). A workaround gets an issue naming its removal condition and is deleted once fixed on `main`.
- Issues: `in progress` label before fixing, removed on merge, verify every fixed issue closes ([create-pr](../../../skills/create-pr/SKILL.md#issues)).
- Platform parity: Linux, macOS and Windows. Never skip, gate or no-op a test per platform without asking ([why](pr-checks-skip-windows-so-dispatch-the-full-matrix.md)). A speed fix works on every platform (epoll, kqueue, Windows `src/runtime/io/windows/platform.c`).
- No merge queue: `main` may break briefly so PRs merge fast (2026-11-13); a red `main` gets a fix thread at once. Split shared files by area, check in no scaffolding `.ms`, close Dependabot PRs.

Apply when: starting any task or opening any PR.
Verify: the PR is non-draft with auto-merge, adds no dependency (or GPL/LGPL one), skips no platform, and adds no comparison table.
