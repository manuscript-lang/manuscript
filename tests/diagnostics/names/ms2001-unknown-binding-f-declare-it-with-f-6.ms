// conform: tags=diagnostics
// conform: phase=check
fn twice[T](r &T!??) Void => return

fn first() Void => twice(f())
// expect-error: MS2001 5:26 unknown binding f
