// conform: tags=diagnostics,generics,modules,stdlib-errors,strings,tier-stdlib,try-result
// conform: phase=check
// conform: origin=pkg/checker/inference_hints_test.go:73 TestReturnOnlyTypeParameterExplicitSpecialization

fn fail[T](message &String) T! => error(Error(message.clone()))

fn first() Int! => fail[Int]("empty")
// expect-exit: 0
