[Wiki](../index.md) › [Compiler and build](index.md)

# A stdlib stub is its native, or a build error

- A stdlib function written `{ ... }` has an empty body. ms1 used to compile a call to it as a call of that empty function: `panic("boom")` did nothing and the program exited 0 (C `ms`: abort, 134).
- A stdlib stub, plain or a method, whose native exists is that extern (`check_project.ms`, `is_native_stub`): `msrt_` or `msstd_` plus `<name>` or `<receiver>_<method>` (`panic` is `msrt_panic`, `List.fill` is `msrt_list_fill`, `Regex.matches` is `msstd_regex_matches`). The method keeps its `List__fill` lookup key; generic instances stay extern (`check_expr.ms`).
- A native that takes the element, key or value descriptor of a collection (`NS_ELEM_DESC`, `NS_KEY_DESC`, `NS_VAL_DESC`) gets it from the first collection operand (`mir/described.ms`, both backends).
- `MirFunc.is_stub` marks the rest; `reachable_stubs` (`mir/stubs.ms`) lists those a program can reach, and `build_unit` fails with "`List.fill` has no lowering in this compiler yet". The check runs right after lowering: the optimizer inlines an empty body away.
- Still unlowered: stubs C expands in its lowering rather than calling a native (`List.group_by`, `map_from_entries`). They stay the build error.
- `String.slice` is not one of them: it clamps by design and never faults.
