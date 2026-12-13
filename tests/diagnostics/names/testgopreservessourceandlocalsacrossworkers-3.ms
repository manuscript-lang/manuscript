// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/lower/gen_test.go:29 TestGoPreservesSourceAndLocalsAcrossWorkers
fn chain() Int => return step15(1)
// expect-error: MS2001 4:26 unknown binding step15
