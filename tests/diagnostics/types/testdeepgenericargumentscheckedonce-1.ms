// conform: tags=diagnostics,formatter,generics,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/inference_work_test.go:16 TestDeepGenericArgumentsCheckedOnce
fn identity[T](value &T) T => value

fn first() Int { ... }
// expect-error: MS3000 6:1 reachable fallthrough in function returning Int; end every path with 'return <Int>' (or make the last branch return)
