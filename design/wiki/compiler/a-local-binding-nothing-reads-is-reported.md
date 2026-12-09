# A local binding nothing reads is reported

`x := e` and `var x = e` that no code reads give MS3000 "local binding x is never read",
reported at the name once the whole program has no other error (`report_unread_bindings`,
`check_state.ms`; marked `late` like the ownership findings). Every name lookup that reads a
local goes through `Checker.local_read`, which marks the binding's site (`local_sites`, kept
beside `local_names` and swapped with it for lambdas, because lambda locals restart at 0).
A read inside the binding's own assignment value (`t = f(t)`) only "feeds" it and gets the
longer message. Only the bare `_` is ignored (2026-12, Chinmay): `_name` is an ordinary name, reported when unread and subject to the shadowing rule, so write `_` in a pattern or `void expr` for a statement. A local whose type is a resource (Closeable or holding one) is not reported: its scope-end `close()` is the use (`permit := WritePermit(...)`). Names in a lambda's default values count
as read. Not yet covered: destructuring, narrowing `if x := ...` and match payload bindings,
and the "string writes {x} but is not an f-string" variant (C: `own/look_stores.c`).
