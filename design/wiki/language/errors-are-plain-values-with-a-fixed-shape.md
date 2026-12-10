[Wiki](../index.md) › [Language](index.md)

# Errors are plain values with a fixed shape

Decision (2026-11-01, updated 2026-11-04): one prelude `type`, `Error(message, kind String? = null, details Map[String, String] = {})`, replaces per-domain error types (`kind` uses errno strings like `"ENOENT"`, `"EBUSY"`; codes of 15 bytes or less are inline). Since 2026-12-09 it is the only failure a result carries ([`T!` always fails with `Error`](a-result-always-fails-with-error.md)).

Evidence: [Error](../../../src/stdlib/core/core.ms), [results guide](../../../documentation/core-language/errors/results.md), [library errors](../../../tests/lang/misc/library-errors.ms), `src/abi/status.h`, [proposal](../../proposals/error-kind-string.md).
Verify: a missing file yields `kind == "ENOENT"` with no import; equal `Error` values compare equal.
