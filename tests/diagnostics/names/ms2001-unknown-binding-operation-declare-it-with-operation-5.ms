// conform: tags=diagnostics
// conform: phase=check
fn caller() Int! => operation()
// expect-error: MS2001 3:21 unknown binding operation; run 'ms search operation' to look up stdlib or project symbols
