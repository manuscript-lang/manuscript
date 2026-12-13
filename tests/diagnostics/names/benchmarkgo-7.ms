// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/lower/performance_test.go:60 BenchmarkGo
fn work() Int => return step % d(1)
// expect-error: MS2001 4:25 unknown binding step; run 'ms search step' to look up stdlib or project symbols
// expect-error: MS2001 4:32 unknown binding d
