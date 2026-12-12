// conform: tags=diagnostics
// conform: phase=check
fn f() Int {
    const x = 1
    return x
}
// expect-error: MS1000 4:13-4:14 expected ':=', found '='
