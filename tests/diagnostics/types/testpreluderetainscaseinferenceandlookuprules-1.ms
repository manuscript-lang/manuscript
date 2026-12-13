// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/prelude_test.go:12 TestPreludeRetainsCaseInferenceAndLookupRules
fn f() Void {
	missing := null
}
// expect-error: MS3080 5:16 cannot infer type of null
