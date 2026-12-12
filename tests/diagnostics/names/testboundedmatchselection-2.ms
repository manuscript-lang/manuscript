// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/match_bounds_test.go:57 TestBoundedMatchSelection
fn unknown(s &Shape) Int => return area(s)
// expect-error: MS2001 4:15 unknown type Shape; declare it with 'type Shape { ... }' / 'enum Shape { ... }' / 'interface Shape { ... }', declare it as a type parameter, or import it
// expect-error: MS2001 4:36 unknown binding area; declare it with 'area := ...' before use, define 'fn area(...) T { ... }', or import it from a module
