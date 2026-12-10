// conform: tags=alternatives,control-flow,diagnostics,formatter,interfaces,match,records,strings,tier-core,try-result
// conform: phase=check,parse
// conform: origin=pkg/tooling/pattern_lint_test.go:44 TestPatternBindingAdvisory
enum Failure {
	NotFound
	Denied(reason String)
}

fn failure_code(cause &Failure) Int {
	match cause {
		NotFound => return 1
		Denied(_) => return 2
	}
}

fn classify(result &Int!) Int {
	match result {
		error(_) => return failure_code(Failure.NotFound)
		ok(value) => return value
	}
}
// expect-exit: 0
