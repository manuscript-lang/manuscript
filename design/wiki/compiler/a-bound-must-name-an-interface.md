# A bound must name an interface

`[T Bound]` on a function or a type is checked once per declaration in
`check_bounds` (`check_project.mn`), not where the generic is used. Three cases,
each reported at the bound: it names a type parameter of the same declaration
(`[T T]`, `[T U, U T]`), it names a record, enum or built-in such as `Int` or
`Error`, or it is unknown (the usual unknown-type message). Only an interface
passes. Type sets (not a plain type name) are skipped.
