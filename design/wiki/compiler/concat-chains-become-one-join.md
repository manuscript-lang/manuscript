[Wiki](../index.md) › [Compiler and build](index.md)

# Concat chains become one join

`opt_module.c` turns a chain of string concats and `Int` formats that nothing else uses into one join: lengths are summed (integers go through `msrt_int_format` into a stack buffer), the result is opened once with `msrt_string_open` and each part copied. The chain is walked outer first, so `a + b + c + d` is one join; two plain strings keep `msrt_string_concat`. `mir_expand` writes the join for f-strings the same way, so string handling stays in MIR instead of numbered runtime entry points (`msrt_string_fmt2..6`, `concat3..6` are gone).

Evidence: [`opt_module.c`](../../../src/compiler/opt/opt_module.c), [`mir_expand.c`](../../../src/compiler/mirpass/mir_expand.c).
Verify: `ms build --emit mir` shows `str.data`, `mem.copy` and one `msrt_string_open` per join.
