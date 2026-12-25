// conform: tags=types,tier-core
// conform: phase=check
fn mismatched_returns() Void {
	f := fn(x Int) {
		if x > 0 { return 1 }
		return "not an int"
	}
	void f(0)
}

fn bare_return_mismatch() Void {
	f := fn(x Int) {
		if x > 0 { return 1 }
		return
	}
	void f(0)
}

fn explicit_fallthrough() Void {
	f := fn(x Int) Int {
		if x > 0 { return 1 }
	}
	void f(0)
}

fn inferred_fallthrough() Void {
	f := fn(x Int) {
		if x > 0 { return 1 }
	}
	void f(0)
}
// expect-error: MS3001
// expect-error: MS3000
// expect-error: MS3000
// expect-error: MS3000
