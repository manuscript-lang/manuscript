# A match binding of a kept value is a view

A pattern binding of a non-copy part (`Link(_, next)`) of a parameter the caller keeps now views the parameter. Before, the flow graph only defined the binding, so with drops on it was freed at the end of its arm and the caller freed it again. LLVM hid the double free when the block was a static unit block; Cranelift (Debug) corrupted the heap and hung at exit in mimalloc (`Link(1, Link(2, End))` then `depth(a)`).

- `HK_MATCH` in `flow.ms` emits `FE_LOOK` from the scrutinee place for each non-copy binding and lists the local in `Flow.pattern_views`. `resolve_views` (`facts.ms`) keeps the view only when its final owner has `parts_kept`; otherwise the binding owns its part again.
- Why not view always: a match on an owned value moves what it binds (`Full(t) => return t`), and a view cannot be moved. The first version viewed always and rejected that program; `own_test.ms` has both cases.
- Open: a match on an owned local that is not `move`d out still frees the binding and the local, so drops on can free twice. The C compiler gives the arms ownership and treats the local as moved (`visit_match` in `src/compiler/own/closers.c`); ms1 does not yet.
- `ms test compiler/own/ms.toml` overflows the stack in Debug and has one failing test ("a call that may park...") on main; run it with `--build-type Release`.
