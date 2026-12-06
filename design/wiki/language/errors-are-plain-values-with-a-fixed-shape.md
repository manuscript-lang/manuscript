[Wiki](../index.md) › [Language](index.md)

# Errors are plain values with a fixed shape

Decision (2026-11-01, updated 2026-11-04): one prelude `type`, `Error(message, kind String? = null, details Map[String, String] = {})`, replaces per-domain error types and narrowing (standard errno codes like `"ENOENT"`, `"EBUSY"`, `"EBADMSG"`, `"EOVERFLOW"`; codes ≤ 15 bytes are inline strings). `T!` is `Result[T, Error]`; `?` needs the identical error type, so custom `E` converts via ordinary functions or `map_error`.

Apply when: adding a fallible stdlib API, a native adapter, or an error example.
Evidence: [Error](../../../src/stdlib/core/core.mn), [results guide](../../../documentation/core-language/errors/results.md), [library errors](../../../tests/lang/misc/library-errors.mn), `src/abi/status.h`, `src/compiler/lower/lower_native.c`, [proposal](../../proposals/error-kind-string.md).
Verify: a missing file yields `kind == "ENOENT"` with no import; two equal `Error` values compare equal.
