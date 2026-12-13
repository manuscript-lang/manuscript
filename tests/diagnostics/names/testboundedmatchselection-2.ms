// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/match_bounds_test.go:57 TestBoundedMatchSelection
fn unknown(s &Shape) Int => return area(s)
// expect-error: MS2001 4:15 unknown type Shape; did you mean 'Shared'?
// expect-fix: 4:15-4:20 "Shared"
// expect-error: MS2001 4:36 unknown binding area; run 'ms search area' to look up stdlib or project symbols
