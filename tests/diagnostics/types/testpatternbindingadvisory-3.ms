// conform: tags=diagnostics,formatter,match,optional,tier-core
// conform: phase=check,parse
// conform: origin=pkg/tooling/pattern_lint_test.go:25 TestPatternBindingAdvisory
fn use(value Int?) Int {
	match value {
		int => return Int
		null => return 0
	}
}
// expect-error: MS3000 6:23 Int is a type name, not a value; write a value of the type instead
