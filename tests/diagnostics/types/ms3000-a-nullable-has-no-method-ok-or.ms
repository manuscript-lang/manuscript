// conform: tags=diagnostics
// conform: phase=check
fn cause(value Int) String => "cause"

fn wrong(value Int?) Int! => value.ok_or_else(cause)
// expect-error: MS3000 5:36 a nullable has no method `ok_or_else`; write `if x != null { ... }` and use `x`
