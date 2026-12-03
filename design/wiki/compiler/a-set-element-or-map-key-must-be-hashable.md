# A set element or map key must be Hashable

`hir/src/check_bounds.ms` decides Hashable from a type's shape (no Float, function, collection or closeable value anywhere in it; a type under test counts as not Hashable) and words the failure as C does (MS3021). `resolve_type_node` and the `Set[K]()` / `Map[K, V]()` constructors report it at the type. This is stage 1 of `design/proposals/self-hosted-bound-checking.md`; Equal, Clonable, Comparable, Numeric, Data and call-site bounds follow.
