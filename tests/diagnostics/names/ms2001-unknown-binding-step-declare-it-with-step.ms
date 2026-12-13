// conform: tags=diagnostics
// conform: phase=check
fn work() Int => return step % d(1)
// expect-error: MS2001 3:25 unknown binding step; run 'ms search step' to look up stdlib or project symbols
// expect-error: MS2001 3:32 unknown binding d
