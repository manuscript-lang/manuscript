// conform: tags=ownership,tier-core
// conform: phase=check
// A bound closure or mutating bound method value holds the places it mutates
// for the duration of a call, so passing it alongside (or calling it with) an
// overlapping place must be rejected to prevent use-after-free.

fn run_with(cb fn() Void, xs &List[String]) Void {
	s := xs[0]
	cb()
	print(s)
}

fn run_pop(cb fn() String?, xs &List[String]) Void {
	s := xs[0]
	void cb()
	print(s)
}

fn bad_closure_arg() Void {
	var xs = ["A".repeat(120)]
	cb := fn() Void {
		void xs.pop()
	}
	run_with(cb, xs)
}

fn bad_bound_method_arg() Void {
	var xs = ["A".repeat(120)]
	run_pop(xs.pop, xs)
}

fn bad_bound_method_alias() Void {
	var xs = ["A".repeat(120)]
	f := xs.pop
	run_pop(f, xs)
}

fn bad_call_closure_with_captured() Void {
	var xs = ["A".repeat(120)]
	cb := fn(other &List[String]) Void {
		s := other[0]
		void xs.pop()
		print(s)
	}
	cb(xs)
}
// expect-error: MS3000 24:5 argument `cb` of `run_with` is moved or changed in place but overlaps argument `xs`; a moved or changed value cannot also be read or changed through another operand, so pass distinct variables, or finish with one operand before using the other
// expect-error: MS3000 29:5 argument `xs.pop` of `run_pop` is moved or changed in place but overlaps argument `xs`; a moved or changed value cannot also be read or changed through another operand, so pass distinct variables, or finish with one operand before using the other
// expect-error: MS3000 35:5 argument `f` of `run_pop` is moved or changed in place but overlaps argument `xs`; a moved or changed value cannot also be read or changed through another operand, so pass distinct variables, or finish with one operand before using the other
// expect-error: MS3000 45:5 the called value `cb` of `cb` is moved or changed in place but overlaps argument `xs`; a moved or changed value cannot also be read or changed through another operand, so pass distinct variables, or finish with one operand before using the other
