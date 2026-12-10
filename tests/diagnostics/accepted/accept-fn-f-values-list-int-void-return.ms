// conform: tags=diagnostics
// conform: phase=check
fn f(values &List[Int?]) Void => return

fn call() Void => f([4])
// expect-exit: 0
