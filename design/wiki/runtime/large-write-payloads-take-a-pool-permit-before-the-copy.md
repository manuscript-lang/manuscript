[Wiki](../index.md) › [Runtime](index.md)

# Large write payloads take a pool permit before the copy

Verified: `/io` on the web benchmark held one 1 MiB clone per in-flight request while only 4 pool threads ran, reaching ~90 MB RSS. Parking the caller in `pool::admit` before `data.clone()` (at most `threads()` permits, no polling) cut it to ~29 MB. The permit is a `Closeable` (`WritePermit`) held by the promise's args, so a cancelled promise releases it.

Apply when: adding a pool-backed call that copies a large caller payload (`src/runtime/io/io_services.c`, [fs.ms](../../../src/stdlib/os/fs.ms), [fixture](../../../tests/lang/stdlib/fs-write-backpressure.ms)).
