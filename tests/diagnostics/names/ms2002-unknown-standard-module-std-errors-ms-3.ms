// conform: tags=diagnostics
// conform: phase=check
import TextError from "@std/errors.ms"

fn fail[T](message &String) T! => error(TextError(message))

fn first() Int! { ... }
// expect-error: MS2002 3:8-3:17 unknown standard module @std/errors.ms
// expect-error: MS2001 5:41 unknown binding TextError; declare it with 'TextError := ...' before use, define 'fn TextError(...) T { ... }', or import it from a module
// expect-error: MS3000 7:1 reachable fallthrough in function returning Int!; end every path with 'return <Int!>' (or make the last branch return)
