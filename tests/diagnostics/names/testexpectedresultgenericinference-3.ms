// conform: tags=diagnostics,formatter,generics,tier-core,try-result
// conform: phase=check,parse
// conform: origin=pkg/compiler/contextual_generics_test.go:56 TestExpectedResultGenericInference
fn failed[T]() T! => error(Failure("empty"))

fn first() Int! => failed()
// expect-error: MS2001 4:28 unknown binding Failure; run 'ms search Failure' to look up stdlib or project symbols
