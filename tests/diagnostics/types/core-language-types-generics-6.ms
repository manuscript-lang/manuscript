// conform: tags=diagnostics,formatter,generics,modules,stdlib-errors,strings,tier-stdlib,try-result
// conform: phase=check,parse
// conform: origin=documentation/core-language/types/generics.md:103

fn fail[T](message &String) T! => error(Error(message))

fn first() Int! => fail("empty")  // T = Int

failed Int! := fail("empty")
// expect-error: MS3070 9:16 a constant takes literals, operators, collections, and other constants; compute this value in a function
