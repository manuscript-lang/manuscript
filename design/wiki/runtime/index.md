[Wiki](../index.md) › Runtime

# Runtime

Cancellation, scheduling, memory, networking, stdlib rules and test helpers.

- [runtime-and-stdlib-change-checklist.md](runtime-and-stdlib-change-checklist.md): core rules for `src/runtime/`, `src/abi/` and `src/stdlib/*.ms`.
- [cancellation-and-faults.md](cancellation-and-faults.md): faults and cancels leave by return, fault records and exit statuses.
- [cancel-sweep-cancels-every-park.md](cancel-sweep-cancels-every-park.md): `make cancel-sweep` rules and its false-leak traps.
- [scheduler-and-promises.md](scheduler-and-promises.md): promise queue, wakes, waits, reactor progress, no polling waits.
- [task-stacks-are-512-kib-slots-in-256-mib-regions.md](task-stacks-are-512-kib-slots-in-256-mib-regions.md): stack slots, growth, guards, deep drops.
- [an-inline-blocking-call-starves-posts-from-other-threads.md](an-inline-blocking-call-starves-posts-from-other-threads.md): when file jobs may run inline.
- [pipes-and-streams.md](pipes-and-streams.md): pipe moves, stream model, pipe performance, stdout flushing.
- [memory-and-startup.md](memory-and-startup.md): exit frees, Bytes views, take passes, startup linking, platform parity.
- [large-write-payloads-take-a-pool-permit-before-the-copy.md](large-write-payloads-take-a-pool-permit-before-the-copy.md): pool admission before copying payloads.
- [linux-programs-link-glibc-unless-static-is-asked.md](linux-programs-link-glibc-unless-static-is-asked.md): glibc 2.28 floor and musl `--static`.
- [natives-and-abi.md](natives-and-abi.md): status externs, libm, shape tables, native ownership rules.
- [http-and-networking.md](http-and-networking.md): HTTP rules, llhttp, connection moves, TLS, network tests.
- [files-and-io.md](files-and-io.md): locks, atomic writes, copy, writer drain, host contracts.
- [stdlib-data-formats.md](stdlib-data-formats.md): YAML, XML, CSV, JSON template and image codec rules.
- [stdlib-text-numbers-collections.md](stdlib-text-numbers-collections.md): strings, time zones, BigInt, collection decisions.
- [test-helpers.md](test-helpers.md): `ms test` runner decisions, fixtures, fault assertions.
- [the-heap-is-8-mib-segments-with-per-thread-pages.md](the-heap-is-8-mib-segments-with-per-thread-pages.md): in-tree allocator design; large blocks grow in place.
