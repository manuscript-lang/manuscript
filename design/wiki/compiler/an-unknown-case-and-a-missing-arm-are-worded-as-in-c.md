# An unknown case and a missing arm are worded as in C

`report_unknown_case` (`member_hint.ms`) words `Type.case` as `unknown or non-nullary alternative case X of T; cases: ... (cases with payloads need call syntax)`, and `Type.case(...)` as `unknown alternative case X of T; cases: ...`. The cases are sorted and cut at 12.

A non-exhaustive match lists the missing cases sorted (12 at most), then the arms in declaration order with their payload names: `'Add(left, right) => ...'`, `'ok(value) => ...'`, `'error(cause) => ...'`; more than 12 arms end in `, ...` (`report_missing_arms`, `check_exhaust.ms`).

An unknown member lists the functions the prelude declares on Result and Optional (`declared_methods`, read from `core/core.ms`), and never `clone` for a primitive.
