// conform: tags=diagnostics
// conform: phase=check
fn area(shape &Shape) Int => shape.area()

fn run() Int => area(Sq(2))
// expect-error: MS2001 3:16 unknown type Shape; did you mean 'Shared'?
// expect-fix: 3:16-3:21 "Shared"
// expect-error: MS2001 5:22 unknown binding Sq
