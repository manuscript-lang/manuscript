// conform: tags=formatter,generics,modules,parser,stdlib-errors,strings,tier-stdlib,try-result
// conform: phase=parse
// conform: origin=pkg/checker/inference_hints_test.go:73 TestReturnOnlyTypeParameterExplicitSpecialization

fn fail[T](message &String) T!Error => error(Error(message))

fn first() Int!Error => fail[Int]("empty")
// expect-format: rewritten
// expect-formatted:
// expect-formatted: fn fail[T](message &String) T! => error(Error(message))
// expect-formatted:
// expect-formatted: fn first() Int! => fail[Int]("empty")
