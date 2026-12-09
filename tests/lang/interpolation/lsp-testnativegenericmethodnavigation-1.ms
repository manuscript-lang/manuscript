// conform: tags=formatter,interpolation,strings,testing,tier-core
// conform: phase=test,parse
// conform: origin=pkg/tooling/lsp/navigation_test.go:86 TestNativeGenericMethodNavigation
fn label(value Int) String {
	return f"{value}"
}

test "methods" {
	void [1].map(transform: label)
	void [2].map[String]
	void " hello ".trim()
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
