// conform: tags=diagnostics
// conform: phase=check
fn f(transform fn(&value) Int) Void => return
// expect-error: MS2001 3:20 unknown type value; run 'ms search value' to look up standard or project types
