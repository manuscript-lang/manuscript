// conform: tags=diagnostics
// conform: phase=check
fn f() Int {
    a := 1 |
        g
    return a
}
// expect-error: MS1000 4:12-4:13 there is no pipe operator; call the function, f(x, a: 1), or the method, x.f(a: 1)
