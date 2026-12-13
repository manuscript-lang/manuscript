// conform: tags=diagnostics,generics,tier-core,try-result
// conform: phase=check
// An unknown expected result type is reported once; the generic call it feeds stays quiet.
fn fail[T](message String) T! => error(Error(message))

fn first() Missing! => fail("empty")
// expect-error: MS2001 6:12 unknown type Missing
