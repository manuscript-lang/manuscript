// conform: tags=diagnostics,generics,modules,stdlib-errors,strings,tier-stdlib,try-result
// conform: phase=check
// conform: origin=pkg/checker/inference_hints_test.go:29 TestReturnOnlyTypeParameterContext

fn fail[T](message &String) T! => error(Error(message))

fn first() Int! { ... }
// expect-error: MS3000 7:1 reachable fallthrough in function returning Int!; end every path with 'return <Int!>' (or make the last branch return)
