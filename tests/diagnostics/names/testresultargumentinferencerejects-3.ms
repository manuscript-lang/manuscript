// conform: tags=diagnostics,generics,tier-core,try-result
// conform: phase=check
// conform: origin=pkg/compiler/result_argument_inference_test.go:181 TestResultArgumentInferenceRejects
fn same[T, E](first &T!, second &T!) Void => return

fn first() Void => same(first: f(), second: other())
// expect-error: MS2001 6:32 unknown binding f
// expect-error: MS2001 6:45 unknown binding other; run 'ms search other' to look up stdlib or project symbols
