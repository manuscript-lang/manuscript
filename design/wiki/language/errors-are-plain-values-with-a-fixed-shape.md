[Wiki](../index.md) › [Language](index.md)

# Errors are plain values with a fixed shape

Decision (2026-11-01, updated 2026-11-04): one prelude `type`, `Error(message, kind String? = null, details Map[String, String] = {})`, replaces per-domain error types and narrowing (standard errno codes like `"ENOENT"`, `"EBUSY"`, `"EBADMSG"`, `"EOVERFLOW"`; codes ≤ 15 bytes are inline strings). Since 2026-12-09 it is the only failure a result carries ([`T!` always fails with `Error`](a-result-always-fails-with-error.md)).

Apply when: adding a fallible stdlib API, a native adapter, or an error example.
Evidence: [Error](../../../src/stdlib/core/core.ms), [results guide](../../../documentation/core-language/errors/results.md), [library errors](../../../tests/lang/misc/library-errors.ms), `src/abi/status.h`, `src/compiler/lower/lower_native.c`, [proposal](../../proposals/error-kind-string.md).
Verify: a missing file yields `kind == "ENOENT"` with no import; two equal `Error` values compare equal.
