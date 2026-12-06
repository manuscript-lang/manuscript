[Wiki](../index.md) › [Language](index.md)

# `for` walks `Iterator[T]` by expansion, not a new loop kind

Decision: `Iterator[T]` (`var fn next() T?`, `src/stdlib/core/core.mn`) makes a `type` iterable. The checker lowers the loop as `while true` calling `it.next()` (with a hidden `var` unless the iterable is a variable or field path, which advances in place and keeps its final state), and lowering and ownership passes read that expansion so no loop-specific lowering exists.

Apply when: adding iteration forms or changing what `for` accepts.
Verify: `tests/lang/stdlib/io-lines.mn` (break/continue, interface-typed iterator, temporary) and `tests/lang/reject/iterator-let-loop.mn`.
