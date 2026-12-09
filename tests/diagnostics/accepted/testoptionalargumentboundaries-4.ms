// conform: tags=aliasing,diagnostics,formatter,optional,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/optional_test.go:27 TestNullableArgumentBoundaries
fn call() Void {
	value Int? := 4
	void value
}
// expect-exit: 0
