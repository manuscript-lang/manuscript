// conform: tags=generics,closures,try-result,tier-core
// conform: phase=run
fn with_result[T](transform fn() T!) T! => transform()

fn main() Void {
	failed := with_result(
		() => {
			if true { return error(Error("expected")) } return ok(4)
		}
	)

	print(failed.is_ok())

	passed := with_result(
		() => {
			if false { return error(Error("expected")) } return ok(4)
		}
	)

	print(passed.get())
}
// expect-exit: 0
// expect-stdout: false
// expect-stdout: 4
