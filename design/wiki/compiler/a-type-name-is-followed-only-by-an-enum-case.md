# A type name is followed only by an enum case

A name that is no local, constant or function but names a type, written before `.member` or `.member(...)`, is reported by `report_type_member` (`member_hint.ms`) with C's words: a primitive or a type with no cases "has no cases or static members, so `Int.parse(...)` does not exist; ...", an interface "is an interface, not an alternative", `nullable` "has no qualified cases", and any other type "has no member x; a type name is followed only by an enum case" (bare form only). It replaces the "unknown binding Box; did you mean 'box'?" report.

A `match` on a name whose type is unknown (a parameter declared with an unknown type) reads no names in its arms, as one on an unknown name does ([the arms rule](a-match-on-an-unknown-name-reads-no-names-in-its-arms.md)).

`Result` is the one enum whose cases are never qualified: `Result.ok(1)` and `Result[Int].ok(1)` report "Result has no qualified cases" ([decision](../language/a-result-always-fails-with-error.md)).
