// conform: tags=diagnostics
// conform: phase=check
fn identity(move callback fn(Int) Int) fn(Int) Int => callback

fn use(move callback fn(Int) Int) Int => identity(callback)(2)
// expect-exit: 0
