// conform: tags=closures,diagnostics,faults,formatter,generics,interfaces,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/defaults_test.go:67 TestDefaultCapturesShareFreely
fn run[T](operation fn() T) T {
	return operation()
}

interface Read {
	fn get() Int
}

fn call(view &Read) Void {
	callback := fn(value Int = view.get()) Int {
		return value
	}
	task := fn() Int {
		return callback()
	}
	void run(task)
}
// expect-exit: 0
