// conform: tags=diagnostics
// conform: phase=check
fn caller() Int! => operation()
// expect-error: MS2001 3:21 unknown binding operation; declare it with 'operation := ...' before use, define 'fn operation(...) T { ... }', or import it from a module
