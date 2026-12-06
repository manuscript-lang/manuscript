[Wiki](../index.md) › [Runtime](index.md)

# Resilience helpers live in `@std/concurrency/resilience.mn`

Decision: `retry`, `rate_limiter`, `CircuitBreaker`, `map_concurrent`, and `Throttle` are plain `.mn` over promises and the monotonic clock (`Cache`, `Debounce`, and `SingleFlight` were deleted with `Shared`).

- `map_concurrent` runs its callback in stripes of promises that only read it.
- `Result` payloads are borrowed, so `CircuitBreaker.call` needs `T` and `E` `Clonable`.
- Token-bucket refills compare earned tokens with remaining room before adding so a near-max-`Int` burst cannot overflow (`resilience.mn` uses past timestamps instead of sleeps).
- The embedded stdlib is baked into `ms`; rebuild `ms` (`cmake --build --preset ci`) after editing stdlib modules before running `mn test`.

Apply when: adding or changing resilience helpers.
Verify: `mn test tests/lang/stdlib/resilience.mn`.
