[Wiki](../index.md) › Runtime

# Runtime

Cancellation, cleanup, resources, networking, promises, and test helpers.

- [A block freed after its allocating thread ended reads as a leak](a-block-freed-after-its-thread-ended-reads-as-a-leak.md): workers wait for the net loop before exiting.
- [The process entry names no optional module](the-process-entry-names-no-optional-module.md): optional runtime modules register hooks on first use.
- [Timed waits are a deadline with a meaning or an event, never a poll](timed-waits-are-deadlines-with-a-meaning-or-an-event.md): event-driven waits rather than polling loops.
- [A busy queue must not poll descriptors on every task switch](a-busy-queue-must-not-poll-descriptors-on-every-task-switch.md): poll descriptors every `POLL_EVERY` (32) switches rather than every switch.
- [A temporary `stdout()` stream must not flush on close](a-temporary-stdout-stream-must-not-flush-on-close.md): flush at exit, `flush()`, spawn, stderr, or fault, not on temporary close.
- [Time zones come from one bundled database that `zone.ms` reads](time-zones-come-from-one-bundled-database-read-in-manuscript.md): `tzdata.bin` across Linux, macOS, and Windows; rebuild with `tools/tzdata/pack.c`.
- [Image codecs are pure Manuscript and allocate only after validating the header](image-codecs-are-pure-manuscript-and-allocate-after-validating.md): `@std/image` codecs validate headers and limits before allocating.
- [Linux programs link glibc unless `--static` is asked](linux-programs-link-glibc-unless-static-is-asked.md): glibc 2.28 stub linking by default; static musl only with `--static`.
- [Streams wait in the source and stages pull directly](streams-wait-in-the-source-and-stages-pull-directly.md): pull-based `Source`/`Sink`/`Transform` streams.
- [An inline blocking call starves posts from other threads](an-inline-blocking-call-starves-posts-from-other-threads.md): `ms_fs_run` runs inline only when alone or `ms_task_others_stalled()`; never widen to joining tasks.
- [Cross-thread promise cost is the sleep and wake, not the mail lock](cross-thread-promise-cost-is-the-sleep-and-wake-not-the-mail-lock.md): lock-free wake path plus short spin.
- [Task stacks are 512 KiB slots in 256 MiB regions](task-stacks-are-512-kib-slots-in-256-mib-regions.md): guarded slots with segment growth up to 511 segments; no stack hibernation in C.
- [A dying receiver is taken by a MIR pass after `lastuse`](a-dying-receiver-is-taken-by-a-mir-pass-after-lastuse.md): `// ms: takes_self` reuses dying string/bytes buffers.
- [Generic natives read and build values through a shape table, not per-type lowering](generic-natives-read-and-build-values-through-shape-tables.md): flat shape tables drive repr, JSON stringify, and decode.
- [A runtime builder makes compiler-laid-out values through a thunk, not a copy of the layout](a-runtime-builder-makes-compiler-laid-out-values-through-a-t.md): untyped `parse` builds `JsonValue` directly.
- [Scheduler stress mode sends every promise to another thread](scheduler-stress-mode-sends-every-promise-to-another-thread.md): `MS_SCHED_STRESS=1` (compiled in C `start.c`) and `make stress-sched`.
- [Faults and cancels leave by return](faults-and-cancels-leave-by-return.md): `unwinding` byte and `fn_unwind_exit`; no cleanup stack or `longjmp`.
- [Cancellation is a host-level flag, not a per-loop poll](cancellation-is-a-host-level-flag-not-a-per-loop-poll.md): global cancel flag + per-task `unwinding` byte.
- [Collection order, failure modes, and stdio cancellation are decided](collection-order-failure-modes-and-stdio-cancellation-are-de.md): insertion-ordered `Map`/`Set` with `Hashable`/`Equal`.
- [Collections are constructed from lists, not chained mutation](collections-are-constructed-from-lists-not-chained-mutation.md): ``Set[Int]([3, 1, 2])`` builds from a list.
- [Faults and test failures reach the CLI as a record](faults-and-test-failures-reach-the-cli-as-a-record.md): structured `MS_FAULT_RECORD` output.
- [Test helper rules](test-helper-rules.md): test plans, fixtures, fault assertions, and helpers.
- [Reactor progress must not depend on the scheduler going idle](reactor-progress-must-not-depend-on-the-scheduler-going-idle.md): service timers/I/O/posts at task switches without blocking.
- [Resilience helpers live in `@std/concurrency/resilience.ms`](resilience-helpers-live-in-concurrency-resilience.md): plain `.ms` `retry`, `rate_limiter`, `CircuitBreaker`, `map_concurrent`, and `Throttle`.
- [Small map slots are copied inline, not by `memcpy`](small-map-slots-are-copied-inline-not-by-memcpy.md): inline slot copies up to ten words.
- [A promise is a queue entry until something must switch to it](a-promise-is-a-queue-entry-until-something-switches-to-it.md): queue-first scheduling, `UNITY_GROUP scheduling`, and `caller_frame()` sites.
- [Runtime and stdlib change checklist](runtime-and-stdlib-change-checklist.md): C runtime, ABI, ownership, cancellation, and stdlib rules.
- [A pipe carries resources by move](a-pipe-carries-resources-by-move.md): `Pipe[T]` requires no `Clonable` bound.
- [Concurrency is promises and pipes only](concurrency-is-promises-and-pipes-only.md): promises, `Pipe`, `for x in stream`, and `serve`.
- [A Bytes view is a cap-zero borrow that is never freed](a-bytes-view-is-a-cap-zero-borrow-never-freed.md): `Bytes.view` borrows without copying; `slice` copies.
- [A pipe read needs no promise when a value is queued](a-pipe-read-needs-no-promise-when-a-value-is-queued.md): fast path for queued `PipeSource.next`.
- [XML comments validate content at every parser site](xml-comments-validate-content-at-every-parser-site.md)
- [Template numbers preserve exact JSON values](template-numbers-preserve-exact-json-values.md): exact coefficient/exponent comparison without `Float` rounding.
- [A listener serves on its own thread unless connections are accepted unbound](a-listener-serves-on-its-own-thread-unless-connections-are-accepted-unbound.md): `accept_pending` + `Placement.Spread`.
- [A pinned stream keeps every promise on its thread, so workers must spread](a-pinned-stream-keeps-every-promise-on-its-thread-so-workers-must-spread.md): `PromiseOptions(placement: Placement.Spread)`.
- [Perf paths need a macOS and Windows equivalent](perf-paths-need-a-macos-and-windows-equivalent.md): functional parity across Linux, macOS, and Windows.
- [ChaCha and BLAKE2 stay in Manuscript](chacha-and-blake2-stay-in-manuscript.md): keep in `.ms` and improve general compiler/runtime paths.
- [The lock-free pipe lane is unused and enabling it gains nothing](the-lock-free-pipe-lane-is-unused-and-enabling-it-gains-nothing.md): `pipe()` uses the locked lane.
- [An extern declared `T!` is a native with a u8 status and trailing out slots](an-extern-that-returns-a-result-is-a-u8-status-plus-out-slots.md): `status` + `// ms: status` mappings in `core.ms`.
- [The C runtime takes idle HTTP connections by claiming their finished read](c-runtime-takes-idle-connections-by-claiming-their-finished-read.md): move finished reads on stalled threads via `http_serve_steal.c`.
- [A BigInt compares by value inside a list, a map or an optional](a-bigint-compares-by-value-inside-collections.md): descriptor/shape walk compares BigInt values.
- [A rebind test takes its port from the kernel for the protocol it rebinds](a-test-that-rebinds-a-port-takes-one-from-the-kernel-per-protocol.md): allocate ephemeral ports per protocol.
- [UTF-8 validation retries the ASCII word check after every scalar](utf8-validation-retries-the-ascii-word-check-after-every-scalar.md): rejected validation and `ascii_decode` fast paths, with numbers.
- [Set and Bool-map inserts copy the entry by constant size](set-and-bool-map-inserts-copy-the-entry-by-constant-size.md): constant-size Int/String insert paths in `map.c`; 460 M to 281 M instructions.
- [Frame tables are made at the first report, not at start-up](frame-tables-are-made-at-the-first-report.md): lazy join/sort; 12 ms off every run of a large program.
