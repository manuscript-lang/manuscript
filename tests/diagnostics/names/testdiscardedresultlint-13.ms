// conform: tags=diagnostics,formatter,tier-core,try-result
// conform: phase=check,parse
// conform: origin=pkg/tooling/result_lint_test.go:27 TestDiscardedResultLint
fn caller() Int! => operation()
// expect-error: MS2001 4:21 unknown binding operation; run 'ms search operation' to look up stdlib or project symbols
