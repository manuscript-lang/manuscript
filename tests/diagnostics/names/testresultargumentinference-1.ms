// conform: tags=diagnostics,formatter,tier-core,try-result
// conform: phase=check,parse
// conform: origin=pkg/compiler/result_argument_inference_test.go:47 TestResultArgumentInference
fn first() Int {
	r Int! := f()
	return h(r)
}
// expect-error: MS2001 5:15 unknown binding f
// expect-error: MS2001 6:12 unknown binding h
