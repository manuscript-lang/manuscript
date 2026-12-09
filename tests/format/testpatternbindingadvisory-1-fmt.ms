// conform: tags=alternatives,formatter,match,parser,records,tier-core
// conform: phase=parse
// conform: origin=pkg/tooling/pattern_lint_test.go:22 TestPatternBindingAdvisory
enum Failure {
	NotFound
	Denied
}

enum Envelope {
	Pair(left, right Failure)
}

fn use(value Envelope) Int {
	match value {
		Pair(_, NotFound) => return 1
	}
}
// expect-format: unchanged
