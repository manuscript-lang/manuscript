# An inferred copy of a function keeps its defaults

`alias := total` is an inferred immutable copy of a named function, and the language says such a copy keeps the function's default arguments. ms1 called it as a function value, which has no defaults, so `alias(counters)` passed garbage for `scale` (`one-owner-moves.mn`).

`check_expr.mn` records `known_callees["<function>#<local id>"] = fid` when a `:=` initializer is a plain function value (`HK_FN_VALUE`), and a call through that local resolves to the function itself, defaults and labels included. The key holds the function name because local ids restart in each function.

- Not covered: a bound method copy (`callback := offset.read`) with an omitted `T?` argument still reads garbage (`callable-default-adapters.mn`). It needs the receiver kept with the method, not just a function id.
- Fixture: `tests/lang/functions/alias-keeps-defaults.mn`.
