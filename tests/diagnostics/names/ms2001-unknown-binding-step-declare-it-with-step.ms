// conform: tags=diagnostics
// conform: phase=check
fn work() Int => return step % d(1)
// expect-error: MS2001 3:25 unknown binding step
// expect-error: MS2001 3:32 unknown binding d
