// conform: tags=closures,diagnostics,faults,formatter,generics,lists,optional,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/hints_test.go:55 TestDiagnosticsStateCauseAndFix
fn pick[T](items &List[T], keep fn(&T) Bool) T? {
	return null
}

fn f() Int {
	nums := [1, 2]
	hit := pick(nums, fn(value Int) Bool => value > 1)
	return hit or 0
}
// expect-exit: 0
