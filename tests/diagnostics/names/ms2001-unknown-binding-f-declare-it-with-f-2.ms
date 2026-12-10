// conform: tags=diagnostics
// conform: phase=check
fn bounded[T Equal](r &T!) Void => return

fn first() Void => bounded(f())
// expect-error: MS2001 5:28 unknown binding f; declare it with 'f := ...' before use, define 'fn f(...) T { ... }', or import it from a module
