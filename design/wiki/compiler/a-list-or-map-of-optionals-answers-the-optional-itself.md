# A list or map of optionals answers the optional itself

`List[Int?].pop()` and `Map[K, Int?].get(k)` return `Int?`, not `Int??`: the HIR makes an optional of an optional the same type (`make_nullable_ty`). ms1 still emitted `pop` and `get` as "flag, then the element", so a result whose type equals the element type read the element with the wrong layout (`pop` of `5` printed `1`). Both back ends now compare the result type with the element or value type: when equal, the element is the answer, an empty list or absent key is the zero optional, and a stored null reads as absent, as C `ms` does.

- Fixtures: `tests/lang/optional/optional-elements-pop-and-get.ms` (Int), `recursive-optional-list-pop.ms` (a record's own optional).
- C `ms` crashes on `Map[K, Node?].get` for a self-referencing record; ms1 answers it correctly on both back ends (checked by hand, not in a fixture because the C gate would fail).
