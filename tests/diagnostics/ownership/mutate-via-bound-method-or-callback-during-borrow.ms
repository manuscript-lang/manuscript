// conform: tags=ownership,tier-core
// conform: phase=check
// Mutating a collection during an active borrow via a bound mutating method
// value (`f := xs.pop; void f()`) or by passing a mutating closure or bound
// method value to a callee (`run(cb)`, `run(xs.pop)`, `run(f)`) must be rejected.

fn run_void(cb fn() Void) Void {
	cb()
}

fn run_pop(cb fn() String?) Void {
	void cb()
}

fn bad_call_bound_method() Void {
	var xs = ["A".repeat(120)]
	f := xs.pop
	s := xs[0]
	void f()
	print(s)
}

fn bad_pass_closure() Void {
	var xs = ["A".repeat(120)]
	cb := fn() Void {
		void xs.pop()
	}
	s := xs[0]
	run_void(cb)
	print(s)
}

fn bad_pass_bound_method() Void {
	var xs = ["A".repeat(120)]
	s := xs[0]
	run_pop(xs.pop)
	print(s)
}

fn bad_pass_bound_method_alias() Void {
	var xs = ["A".repeat(120)]
	f := xs.pop
	s := xs[0]
	run_pop(f)
	print(s)
}
// expect-error: MS3000 29:5 cannot invoke mutating callable while `s` still borrows the mutated value; finish using `s` first
