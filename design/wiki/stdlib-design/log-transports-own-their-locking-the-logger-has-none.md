[Wiki](../index.md) › [Standard-library design](index.md)

# Each logger owns its transport; there is no lock

Decision: `Logger` (a concrete `type`, so ``info[F Data = Void](message String, fields F? = null)``, `log`, and `child` can be generic) never locks. `Transport.duplicate()` gives each child/thread its own transport onto the destination, so loggers share nothing and need no lock.

Because promises only read their captures and `Shared` is gone, one transport is never mutated concurrently. `Logger` is `Closeable`: `move fn close() Void!` moves and closes its own transport on every scope exit.

Apply when: changing `Logger`, `Transport`, or `@std/log.mn`.
Verify: `tests/lang/stdlib/log.mn` ("loggers on several threads never interleave").
