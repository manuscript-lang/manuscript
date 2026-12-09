[Wiki](../index.md) › [Runtime](index.md)

# An extern declared `T!` is a native with a u8 status and trailing out slots

Decided: a native called as `extern fn f(args) T!` returns a `u8` status (`src/abi/status.h`, 0 is ok) and writes the ok payload through a trailing `out` address and, when it can explain itself, a message through a last `err ErrSlot` string. Lowering (`fn_status_call`, `lower_native.c`) allocates the slots, calls the native, and builds `ok(payload)` or `error(Error)`. The `Error` comes from the stdlib function `msstd_status_error` in `src/stdlib/core/core.ms`: kind and words per status, `<words>` or `<words>: <text>`, the native's text appended after a colon, and `-` words meaning the native's text is the whole message. There is no domain prefix: the message is the status words, or the words and the native's own text.

Apply when: adding a fallible native (declare `-> u8`, put `out` before `err`, set the err string only on failure) or a status code (add it to `status.h`, `status_kind` and `status_words`).
Rules: keep the status table in `.ms`, not in lowering. A module that words a status differently is a special case in `msstd_status_error` (filesystem not-found today); the Rust era read `// ms: words` comments instead.
Evidence: [lower_native.c](../../../src/compiler/lower/lower_native.c), [core.ms](../../../src/stdlib/core/core.ms), [status.h](../../../src/abi/status.h).
Verify: `BigInt.divide` by zero gives `invalid input` with kind `EINVAL`; `canonicalize("/nonexistent/file")` gives `file or directory not found: /nonexistent/file`.

Verified (2026-12-09): the convention is for the standard library's natives only. A program's own `extern fn f() T!` is rejected ("an extern cannot return a result"): lowering never gave it a status call, so it would have read a C return value as a Manuscript result. The older check for a custom extern error enum (`code`/`message` cases) was removed with custom error types; it never had a lowering either. Fixture: `tests/diagnostics/types/extern-signature-rejected.ms`.
