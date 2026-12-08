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
// expect-error: MS3000 19:10 cannot change `xs` while `s` borrows it (binding of a part of it, at 18:5); finish using `s` before this, or reorder so the change comes after its last use; end its initializer with `.clone()` only if it needs its own value
// expect-error: MS3000 29:14 cannot change `xs` while `s` borrows it (binding of a part of it, at 28:5); finish using `s` before this, or reorder so the change comes after its last use; end its initializer with `.clone()` only if it needs its own value
// expect-error: MS3000 36:13 cannot change `xs` while `s` borrows it (binding of a part of it, at 35:5); finish using `s` before this, or reorder so the change comes after its last use; end its initializer with `.clone()` only if it needs its own value
// expect-error: MS3000 44:13 cannot change `xs` while `s` borrows it (binding of a part of it, at 43:5); finish using `s` before this, or reorder so the change comes after its last use; end its initializer with `.clone()` only if it needs its own value
