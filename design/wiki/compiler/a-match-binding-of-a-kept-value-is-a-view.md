# A match binding of a kept value is a view

A pattern binding of a non-copy part (`Link(_, next)`) of a borrowed parameter must view it. When it was only defined, drops freed it at the end of its arm and again in the caller; Cranelift (Debug) then corrupted the heap and hung at exit in mimalloc (`Chain.Link(1, Chain.Link(2, End))`, then `depth(a)`). `HK_MATCH` in `flow.ms` now binds the pattern variables as views (#7995, #7998); the counting runtime shows 0 live blocks in Debug.

- A view cannot be moved, so the flow must still let an arm own what a consumed or fresh scrutinee gives it (`Full(t) => return t` on a `move` parameter). `own_test.ms` has both cases.
- Open: a match on an owned local that is not `move`d out may still free the binding and the local when drops are on (the C compiler treats the local as moved).
- `ms test compiler/own/ms.toml` overflows the stack in Debug and has one failing test ("a call that may park...") on main; run it with `--build-type Release`.
