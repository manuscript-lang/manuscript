[Wiki](../index.md) › [Compiler and build](index.md)

# Native omissions are declared in the standard declaration

Verified: defaults for native functions, methods, and constructor fields are written in the standard `.ms` declaration and checked as ordinary expressions. Constructor omission follows source metadata, application implementations inherit standard interface default permissions and receive concrete values, and native compositions pass `some(n)` through source-defined streams.

Apply when: adding native defaults, changing source/native signatures, or implementing stream compositions.
Evidence: native default checking, [native defaults fixture](../../../tests/lang/stdlib/defaults.ms), [stdlib revamp fixture](../../../tests/lang/control-flow/stdlib-revamp.ms).
Verify: exercise stored, bound, and generic calls that omit a defaulted argument and fresh records; omit a limit through an application-defined ReadStream and match `none`.

## Native receiver operations are derived from the declaration

Verified: a bodiless inherent method of a standard type is a native receiver operation, found by the loader (`src/compiler/check/implements.c`); there is no table of bindings. Its native identity is the method name, so lowering tells receivers apart by type: a `native == "chars"` test also needs `str_recv`, and `abs`, `sign` and `compare` check `is_int` or `is_float`. Kept callbacks and owned values are declared with `move` in the `.ms` declaration (`fn var List[T].append(move value T)`, `extern fn msrt_promise_start(id Int, move work fn() Void)`); the checker reads only that. Chinmay declined `.ms` markers in 2026-11-03 and reversed it on 2026-11-17 ([declared move mode](../../proposals/declared-move-mode.md)). Lowering reads the runtime's per-function flags (`@borrows`, `@keeps`, `@leaf`, `@checks=`, `@twin=`, `ms-op:`) from comments in the runtime headers, embedded as `ms_native_sigs` (`cmake/EmbedNativeSigs.cmake`, `src/compiler/natives/native_sigs.h`).
Apply when: adding a native method or a receiver-specific lowering arm; a name-only match collides with other receivers.
Verify: `make conform`; `extern_move_markers_match_the_runtime_flags`.

Decision (Chinmay, 2026-11-03): the duration units are methods, `3.seconds()`, `500.milliseconds()`, `2.minutes()`, declared on `IntOperations` in `intrinsics.ms` and lowered by receiver type to the runtime's checked `msstd_time_int_*`; the property form `3.seconds` and its checker special case are gone. `.seconds` on a `Timestamp` is a field and is unchanged.

Verified (2026-11-29): `equals` on a standard type that has no runtime `equals` (an `Int` behind `T Equal`) is the comparison `==` makes (`fn_value_operation`), not the shape walker; the walker made `List.contains` of Ints 40x slower ([result](../../../bench/perf/stdlib/results/lists-2026-11-29.md)).

## Native type facts: self-hosted compiler reads one schema

Decision (Chinmay, 2026-12-03): the self-hosted compiler reads which standard types copy as data, each extern type's `repr`, and the intrinsic methods (method, module, type) from `src/abi/native_types.json` through `tools/ms1/scripts/gen-abi.ms` (`tools/ms1/natives/src/native_sigs.ms`); it scans no comment. Chinmay ruled that no C code is deleted: C `ms` still reads the `ms-repr:` comments and `// ms: data` markers, so the schema and those comments must agree until C is retired.
Verify: `ms run tools/ms1/scripts/gen-abi.ms -- --check tools/ms1/natives/src`.
