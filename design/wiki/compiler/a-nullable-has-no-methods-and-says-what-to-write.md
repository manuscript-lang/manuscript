# A nullable has no methods and says what to write

A call of a method a nullable once had (`is_none`, `is_some`, `get`, `get_or`, `or_else`, `map`, `and_then`, `ok_or`, `ok_or_else`) reports MS3000 "a nullable has no method `m`; write ..." instead of an unknown member (`removed_nullable_write` in `member_hint.mn`, as C's `nullable_methods.c`). `x.ok_or(c)` also carries the machine fix `ok_or(x, c)` built from the written text (`attach_ok_or_fix`); the other rewrites carry no fix yet.

A fallback `or` whose left side is already in error is of unknown type, so no "expected Int, found Bool" follows.
