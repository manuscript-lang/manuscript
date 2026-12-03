# An unknown-member hint follows C's order

`report_unknown_member` (`hir/src/member_hint.ms`, a port of `members.c`) builds the MS2001 text in C's order: a name the module declares as a function, an Optional or Result read as in other languages, a payload that has the member, a rename (`some`, `every`, `List.get`, `Map.set`) or a synonym (`includes` for `contains`), a near name (the full list follows only up to 40 names), the list of names, then the "no fields or operations" fallback. A Result's `wait` gets a `.wait()` drop fix. The receiver is shown with `type_show`, so a list reads `List[Int]`.

Names come from `member_names`: struct fields, `intrinsic_members` for built-in scalars and String, and the functions the prelude declares on List, Map, Set, Result and Optional, found through `fn_names`. Not yet ported: the bound-based hints for a type variable, and the removed nullable methods.

A `for` over a non-iterable, unary `-` on a non-number and `<` on a type with no order use C's wording ("for requires List, Set, Map, a ReadStream, or an Iterator"; "unary - requires a numeric operand, found T"; "ordering requires Comparable operands").

The `available:` list of a number omits `to_string` and `clone`, as C does (a String's own `to_string` is omitted too).
