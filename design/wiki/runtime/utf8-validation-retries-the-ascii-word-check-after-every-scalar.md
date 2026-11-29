[Wiki](../index.md) › [Runtime](index.md)

# UTF-8 validation retries the ASCII word check after every scalar

Verified (2026-11-29, rejected experiments): two faster-looking paths for text checks lost on the suite.
- `ms_utf8_invalid_at` (`src/base/utf8.h`) walking scalar by scalar to the end of a failed eight-byte window cut dense non-ASCII text (`héllo wörld`) from 85 to 57 ms, but cost mostly-ASCII programs up to +0.8% instructions (grep, treegrep, logstats). An inline two-byte case on top cut instructions further and slowed wall time (branch misses).
- `ascii_decode` as `decode_utf8` plus a scalar count was 3x faster on valid ASCII, but valid non-ASCII input then validated and copied the whole text before failing (512 KiB of accents: 39 ns to 3.3 ms).

Apply when: speeding up `decode_utf8`, `ascii_decode` or another text check. Measure mostly-ASCII and dense non-ASCII inputs and the 23-program suite.
Evidence: [utf8.h](../../../src/base/utf8.h), [encoding.ms](../../../src/stdlib/data/encoding.ms) `ascii_decode`.
