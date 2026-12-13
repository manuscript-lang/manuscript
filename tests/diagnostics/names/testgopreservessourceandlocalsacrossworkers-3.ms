// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/lower/gen_test.go:29 TestGoPreservesSourceAndLocalsAcrossWorkers
fn chain() Int => return step15(1)
// expect-error: MS2001 4:26 unknown binding step15; run 'ms search step15' to look up stdlib or project symbols
