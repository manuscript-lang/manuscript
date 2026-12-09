[Wiki](../index.md) › [Runtime](index.md)

# A split stdlib parser builds its public enum through a generic interface

Decision: `@std/data/yaml.ms` keeps `YamlValue`, `YamlOptions`, `parse`, `parse_all` and `stringify`; the parser lives in `internal/yaml_*.ms` and is generic (`[V Clonable, B Build[V]]`), building values through the `Build` interface that `yaml.ms` implements. Modules have no re-exports and an alias of an enum has no cases (`Alias.Case` fails), so an internal module cannot name the public enum, and a second internal tree plus a copy would double parse allocations.

Verified (flow-heavy parse 524 M to 398 M instructions, block and text parse within 2%, `stringify` flat):
- Iterating a `Map` or `List` that arrives as a parameter copies the entries (`collect` plus clone glue, 30-60% slower `stringify`); match the enum and loop inside the arm.
- A `var` parameter of an interface method does not write back through a generic bound; return the entries (`merge_source`) and add them in the caller.
- A generic type alias (`type Doc = Parser[A, B]`) crashed lowering (`<invalid>`); spell the type out.
- Moving a field out of a borrowed record is rejected; pass `move` records or build the result in one constructor. A nullable narrowed only by an early `return` still prints as `some(..)` in an f-string.
- Cross-module calls are not inlined: keep per-byte helpers (`is_plain_key`, `plain_integer`) in the module that calls them in a loop.

Apply when: splitting a public stdlib module whose enum is also its parse result.
Evidence: [yaml.ms](../../../src/stdlib/data/yaml.ms), [yaml_build.ms](../../../src/stdlib/internal/yaml_build.ms), [yaml tests](../../../tests/lang/stdlib/yaml.ms).
Verify: `ms test tests/lang/stdlib/yaml.ms`, `yaml-regressions.ms` and the `yaml_suite` project.
