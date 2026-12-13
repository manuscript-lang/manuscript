// conform: tags=diagnostics,generics,tier-core,try-result
// conform: phase=check
// `T!!` takes a result of a result; an unknown payload is reported once, at its use.
fn nested[T](r &T!!) Void => return

fn known(r &Int!!) Void => nested(r)

fn first(r &Missing!!) Void => nested(r)
// expect-error: MS2001 8:13 unknown type Missing; run 'ms search Missing' to look up standard or project types
