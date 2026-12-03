# `for` over a value with `next` calls it until null

ms1 lowered `for x in source` to nothing for any source but a list, range or map: the loop body never ran and no diagnostic said so (`read_all`, `collect`, `LineReader` loops all returned empty). `check_for_iterator` in `check_expr.ms` now builds `while true { r := source.next(); if r == null { break }; x := r!; body }` in HIR:

- A `T?!` answer goes through `HK_TRY`, so an error leaves the function as `?` would. A `next` with extra optional parameters (`ReadStream.next(timeout)`) gets `null` for each, as C does.
- A `var next` on a variable or field path is advanced in place (`check_lvalue_ptr`), so the iterator keeps its final state; any other source is held in a loop-owned local. An interface-typed source goes through `HK_IFACE_CALL`.
- A `Set[T]` loops over `HK_MAP_KEYS`. A source with no `next` is now an error, not silence.
- `BytesBuilder.drain` and `drain_string` returned the builder without emptying it (`PTR_STORE` of an empty value now); the buffered writer re-sent old bytes.
- Regression fixture: `tests/lang/control-flow/for-over-iterators.ms`.
