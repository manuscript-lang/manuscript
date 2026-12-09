// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/prelude_test.go:14 TestPreludeRetainsCaseInferenceAndLookupRules
fn f() Void {
	result := error(cause: Error("failed"))
}
// expect-error: MS3080 5:15 cannot infer the success type of this result; annotate the binding, e.g. r Int! := error(cause), or pass it where a T! is expected
