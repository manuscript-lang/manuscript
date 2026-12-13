// conform: tags=diagnostics
// conform: phase=check
fn boxed(value &SetBuilder[Int]) Void => return
// expect-error: MS2001 3:17 unknown type SetBuilder; run 'ms search SetBuilder' to look up standard or project types
