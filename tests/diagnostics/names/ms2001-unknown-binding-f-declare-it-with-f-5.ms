// conform: tags=diagnostics
// conform: phase=check
fn values[T](r &List[T!]) Void => return

fn first() Void => values([f()])
// expect-error: MS2001 5:28 unknown binding f
