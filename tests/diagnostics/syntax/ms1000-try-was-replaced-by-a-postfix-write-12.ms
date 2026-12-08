// conform: tags=diagnostics
// conform: phase=check
fn run(n Int) Int {
    a := n | .size() | try .m() | .k
    return a
}
// expect-error: MS1000 4:14-4:15 expected an expression, found '.'; write a value, name, call, or literal here
