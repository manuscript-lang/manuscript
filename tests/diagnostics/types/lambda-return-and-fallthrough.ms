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
// expect-error: MS3001 6:16 expected Int, found String (in the return value)
// expect-error: MS3000 14:9 bare return requires Void or Void!; this function returns Int, so write 'return <value>'
// expect-error: MS3000 20:10 reachable fallthrough in function returning Int; end every path with 'return <Int>' (or make the last branch return)
// expect-error: MS3000 27:10 reachable fallthrough in function returning Int; end every path with 'return <Int>' (or make the last branch return)
