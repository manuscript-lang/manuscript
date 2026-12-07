[Wiki](../index.md) › [Runtime](index.md)

# A bundled `extern fn` must match its `ms-sig` operand for operand

Decided: the checker compares every bundled `extern fn` with the `ms-sig:` comment of the runtime native it calls (`externs_check_native_sig`, `src/compiler/check/externs_native.c`). Each declared parameter has a class: string, list or bytes, map or set, presence flag (an optional), record (the runtime takes its fields as several parameters) or other value. The declared classes, then the result, must be all of the prototype's classes; descriptors, shape tables and comparators are the runtime's own and are skipped. The result is a number or enum in the C return value; a string, list, map or other value in a trailing out parameter; a `Result` or optional as a `u8` status with the payload in the out parameter and, for a `Result`, an optional error string. A mismatch is a type error in the std module.

Apply when: adding or changing a native, its `.ms` declaration or its `ms-sig:`; change both together.
Evidence: the check found `msstd_fs_file_read_lines` declared `Int?` but taking plain `i64`, so a call without limits did not pass "none"; it now takes presence flags like its siblings (`tests/lang/stdlib/fs-read-lines-defaults.ms`).
Direction: [natives on the C ABI](../../proposals/natives-on-the-c-abi.md) derives the whole prototype from the declaration; this check is its first stage.
