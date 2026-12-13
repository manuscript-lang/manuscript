// conform: tags=diagnostics,formatter,optional,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/nested_literal_test.go:127 TestNestedUninferableConstructorReportsOnce
fn f() Void {
	x := null
}
// expect-error: MS3080 5:10 cannot infer type of null
