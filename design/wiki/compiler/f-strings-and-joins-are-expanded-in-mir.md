[Wiki](../index.md) › [Compiler and build](index.md)

# F-strings and string joins are expanded in MIR, not passed to a runtime join

Verified: `f"{a}{n}{b}"` and `a + b + c` lower to one join call of any length (`TEXT_MAX_PIECES` is 16; two strings and no `Int` stay `msrt_string_concat`). `mir_expand` formats each `Int` via `msrt_int_format` into `MIR_BYTES`, sums lengths with `str.bytes`, calls `msrt_string_open(total, slot)`, and copies parts with `str.data` + `mem.copy`. String handling stays in MIR rather than numbered runtime entry points (`msrt_string_fmt2..6`, `append_fmt1..5`, `concat3..6` are gone).

- In-place append (`s = s + f"..."` when the first string dies at the call) uses `MR_STRING_JOIN_GROW`: `msrt_string_extend(frame, total)` grows or moves, and `msrt_string_close` frees the old block only after all copies finish (preserving views into the old string).
- `List.pop` lowers inline (`list.len`, `list.take`, `list.droplast`); `BytesBuilder.append` and `strfast`/`bytesfast`/`opt_probe` match externs by `MirExtern` role from `lower_native_roles.c` (`lower_native.c`). When a pass seems inactive, inspect `mn build --emit mir --opt` for the extern's role.

Apply when: changing string building, adding an f-string part kind, or wiring fast-path roles.
Evidence: [`mir_expand.c`](../../../src/compiler/mir/mir_expand.c), [`opt_strfuse.c`](../../../src/compiler/opt/opt_strfuse.c), `src/compiler/lower/lower_native_roles.c`.
Verify: `mn build --emit mir` shows `str.data`, `mem.copy`, and one `msrt_string_open` per join; `make conform` passes.
