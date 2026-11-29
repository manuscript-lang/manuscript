// conform: tags=testing,tier-core
// conform: phase=check
type ErrA {
	msg String
}

type ErrB {
	msg String
}

fn fail_a() Result[Int, ErrA] {
	return error(ErrA("a"))
}

fn fail_b() Result[Int, ErrB] {
	return error(ErrB("b"))
}

fn take_fn(f fn() Result[Int, ErrA]) Void {
	void f()
}

fn check_lambda() Void {
	f := () => {
		a := fail_a()?
		b := fail_b()?
		if a + b == 0 {
			return fail_a()
		}
		return fail_a()
	}
	take_fn(f)
}
// expect-error: MS3000 26:14 '?' requires the same error type; this function returns Result[Int, ErrA] but the operand fails with ErrB, so change the return error type or translate the error with map_error
