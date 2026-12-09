// conform: tags=diagnostics
// conform: phase=check
fn work() Int! {
    return Result[Int].|
}
// expect-error: MS1000 4:24-4:25 expected a name, found '|'
