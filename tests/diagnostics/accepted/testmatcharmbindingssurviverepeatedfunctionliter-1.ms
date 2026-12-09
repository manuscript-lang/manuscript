// conform: tags=closures,diagnostics,formatter,generics,match,tier-core,try-result
// conform: phase=check,parse
// conform: origin=pkg/checker/optional_test.go:34 TestMatchArmBindingsSurviveRepeatedFunctionLiteralChecks
fn call[T](operation fn() T) T {
	return operation()
}

fn get() Int! => return ok(value: 1)

fn note() Void => return

fn run() Void {
	call(
		operation: fn() Int {
			match get() {
				ok(_) => note()
				error(_) => note()

			} return 0
		}
	)
}
// expect-exit: 0
