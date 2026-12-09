// conform: tags=closures,try-result,tier-core
// conform: phase=check
// Several `?` in one lambda, over results with different success types, settle the
// lambda's result as a result.
fn count() Int! => ok(1)

fn label() String! => ok("a")

fn take(f fn() Int!) Void {
	void f()
}

fn check_lambda() Void {
	f := () => {
		a := count()?
		b := label()?
		if a + (b.length().to_int() or 0) == 0 {
			return count()
		}
		return count()
	}
	take(f)
}
// expect-exit: 0
