[Wiki](../index.md) › [Repository maintenance](index.md)

# Standing project rules from the owner

Decision (Chinmay): these rules apply to every PR and thread. Each line points to the page or doc that owns the detail.

- PRs: open ready for review, never as drafts, with squash auto-merge on; the owner does not review ([create-pr](../../../skills/create-pr/SKILL.md#merging)).
- Platform parity: Linux, macOS and Windows stay at parity. Never skip, gate or no-op a test on a platform without asking the owner ([why Windows needs a dispatch](pr-checks-skip-windows-so-dispatch-the-full-matrix.md)).
- Stack PRs and cut idle time: start the next slice on the open branch (base it on the previous PR's branch, retarget to `main` when it merges) instead of waiting for gates or CI; a failure found later is fixed on the branch that owns it and merged forward.
- Cross-platform fixes: a speed fix should work on every platform, not only Linux epoll: check that a scheduler, reactor, or server change has a kqueue (macOS) and libuv/Windows path (`src/runtime/io/windows/platform.c`). Measuring on Linux is enough.
- Workarounds: each gets an issue naming its removal condition, and is deleted once the real fix is on `main`.
- Manuscript first: behavior goes in stdlib `.ms`; C keeps small, general runtime primitives.
- The C compiler (`src/`) is THE Manuscript compiler. Self-hosted `ms1` (`tools/ms1/`, written in Manuscript) is an experimental side project and a large benchmark workload, not the shipping compiler. Default all compiler, runtime and stdlib work to C; port proven ideas from ms1 back to C; change ms1 only when a task names it. This replaces the 2026-12-06 "ms1 priority, C is being retired" direction (Chinmay, 2026-12-07).
- Dependencies: never add a third-party library or package without asking the owner. Prefer the C standard library, and replace a low-value dependency with in-house code. Never link an LGPL or GPL library: programs link statically (libidn2 was rejected, 2026-11). curl stays.
- Toolchain: in-process LLVM is the Release backend (`src/compiler/emit/`) and Cranelift (`src/compiler/emit_cl/`) is always available as the Debug backend (not a fallback). `lld` stays a child process; the owner declined bundling it in-process (2026-11).
- Memory model: one owner per value, no refcounting, no implicit copies, borrow by default, `.clone()` the only copy, scalars always copy ([references](../../../documentation/core-language/types/references.md), [signature modes](../language/a-signature-states-how-each-parameter-is-treated.md)). Rebase on `main` before merging and update old reference usages.
- Self-review: read the full diff of every PR before opening it, ideally with an independent reviewer subagent that has not seen your reasoning. Check for guessed limits, special cases, duplicated backend logic, raw `malloc`/`free`, frozen or skipped tests, leaks, and files over 1000 lines, and say what the review found in the PR body (Chinmay, 2026-12-03).
- Issues: add the `in progress` label before fixing one, remove it when the fixing PR merges, and close every issue it fixes, verifying each ([fix-issue](../../../skills/fix-issue/SKILL.md)).
- No hacky fixes: [fix the root cause](fixes-address-the-root-cause-not-a-name-or-shape.md).
- No merge queue: `main` may break briefly so PRs merge fast (Chinmay, 2026-11-13, replacing the earlier green-before-merge rule); a red `main` gets a fix thread at once. Split shared files by area so parallel PRs do not conflict, and do not check in scaffolding `.ms` files; test locally until ready. Close Dependabot PRs.
- Stdlib externs live in internal modules, with no `...` stubs; types carry methods instead of getter functions. Go parity means the same outcome in an idiomatic Manuscript way, not a 1:1 API.
- Prefer hardening and polish over new features; a new module gets a fuzz pass ([bug-bash](../../../skills/bug-bash/SKILL.md)).
- Linux binaries need only libc and libm, linked statically with the C runtime against glibc 2.28 stubs; static musl only with `--static` ([details](../runtime/linux-programs-link-glibc-unless-static-is-asked.md)).
- Threads: keep cross-thread state minimal and avoid complex locking. Only a few things cross a thread boundary; everything else runs on one thread (workers).
- No comparison tables: do not put tables comparing Manuscript with Go, Python, Node, Rust or any other language or API in docs, wiki, READMEs or proposals (for example Go-to-Manuscript API mappings). Give idiom guidance as plain prose. Dated benchmark result pages under `bench/` stay as measurement evidence.

Performance and design direction (Chinmay, 2026-11): see also [data-oriented perf](../benchmarks-and-performance/perf-work-follows-data-oriented-design-and-removes-caches.md).

- Natural code is as fast as C: writing Manuscript costs no more speed than writing C, with no hand-tuning. Get there with better data structures and algorithms, never hacks or per-shape tweaks.
- Optimizations are general passes, not patches (the Rust implementation's patchy approach is the counterexample). MIR passes should match what V8 does: fusion, jump threading and similar.
- Question archaic or artifact designs. Update `type` fields in place, not through cells or hidden copies; prefer stack over heap.
- Scheduler and web-server paths stay extremely fast and beat other runtimes.
- Benchmarks compare against checked C (overflow and bounds checks on).
- Errors are specific: name the failing value, place and expected form, not a generic message.
- Do not unwrap an optional with `if v := x`; narrow with `v != null`.

Apply when: starting any task or opening any PR.
Verify: the PR is non-draft with auto-merge, adds no dependency (and no GPL or LGPL one), and skips no platform, and adds no language-comparison table.
