# A built-in type's members come from the standard library

`report_unknown_member` lists the members of `String`, the integers and the floats from `core/intrinsics.ms` (the `<Type>Operations` interfaces) and from the `Ordered` functions in `collections/ordering.ms`, read through `intrinsic_members` (`hir/src/intrinsic_members.ms`). A hand-written list drifted from C's (24 names against 60).

- A primitive has no `clone`, and a String has no `to_string` (dropped in `report_unknown_member`), as in C's `members.c`.
- More than 40 names list only those starting with the written name's first letter, then `; N members in total` (`available_members`).
- List, Map, Set and Bytes lists are still written by hand; move them here when their operations are declared.
