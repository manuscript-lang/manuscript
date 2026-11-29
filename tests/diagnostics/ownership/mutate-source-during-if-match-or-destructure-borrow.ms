// conform: tags=ownership,diagnostics
// conform: phase=check
// Mutating a container while a view bound by `if`, `match`, or destructuring
// is still used must be rejected rather than causing a use-after-free.

type Pair {
	a String
	b String
}

fn get_res(hold xs List[String]) &String! {
	s := xs.first()
	if s == null { return error(Error("empty")) }
	return ok(s)
}

fn mutate_during_if_bind() Void {
	var xs = ["alpha".repeat(20)]
	if s := get_res(xs) {
		void xs.pop() // expect-error: cannot change `xs` while `s` borrows it
		print(s)
	}
}

fn mutate_during_match_arm() Void {
	var xs = ["alpha".repeat(20)]
	match get_res(xs) {
		ok(s) => {
			void xs.pop() // expect-error: cannot change `xs` while `s` borrows it
			print(s)
		}
		error(e) => print(e.message)
	}
}

fn mutate_during_list_destructure() Void {
	var xs = ["alpha".repeat(20)]
	[s] := xs
	void xs.pop() // expect-error: cannot change `xs` while `s` borrows it
	print(s)
}

fn mutate_during_record_destructure() Void {
	var xs = [Pair("alpha".repeat(20), "beta".repeat(20))]
	p := xs.first()
	if p != null {
		{a, b} := p
		void xs.pop() // expect-error: cannot change `xs` while `a` borrows it
		print(a)
	}
}
// expect-error: MS3000 20:14 cannot change `xs` while `s` borrows it (binding of a part of it, at 19:8); finish using `s` before this, or give `s` its own value by ending its initializer with `.clone()`
// expect-error: MS3000 29:18 cannot change `xs` while `s` borrows it (binding of a part of it, at 28:12); finish using `s` before this, or give `s` its own value by ending its initializer with `.clone()`
// expect-error: MS3000 39:10 cannot change `xs` while `s` borrows it (binding of a part of it, at 38:6); finish using `s` before this, or give `s` its own value by ending its initializer with `.clone()`
// expect-error: MS3000 48:14 cannot change `xs` while `a` borrows it (binding of a part of it, at 47:10); finish using `a` before this, or give `a` its own value by ending its initializer with `.clone()`
