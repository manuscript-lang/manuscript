# A set element or map key must be Hashable

`hir/src/check_bounds.ms` decides Hashable from a type's shape (no Float, function, collection or closeable value anywhere in it; a type under test counts as not Hashable) and words the failure as C does (MS3021). `resolve_type_node` and the `Set[K]()` / `Map[K, V]()` constructors report it at the type. This is stage 1 of `design/proposals/self-hosted-bound-checking.md`; Equal, Clonable, Comparable, Numeric, Data and call-site bounds follow.

A method of the standard library that bounds its receiver's element (`fn List[T Comparable].max`, `fn List[T Numeric].sum`) is read from `collections/collections.ms` (`receiver_bounds`, keyed `List.max/0` by parameter count because `sort` has a bounded and an unbounded form). A list method whose element fails the bound reports "max requires Plain to be Comparable; ..." as an unknown member. Only list receivers so far.
