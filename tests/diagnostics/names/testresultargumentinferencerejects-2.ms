// conform: tags=diagnostics,formatter,generics,tier-core,try-result
// conform: phase=check,parse
// conform: origin=pkg/compiler/result_argument_inference_test.go:179 TestResultArgumentInferenceRejects
fn domain[T](r &T!) Void => return

fn first() Void => domain(f())
// expect-error: MS2001 6:27 unknown binding f; declare it with 'f := ...' before use, define 'fn f(...) T { ... }', or import it from a module
