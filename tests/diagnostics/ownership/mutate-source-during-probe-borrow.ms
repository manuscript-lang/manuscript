// conform: tags=ownership,tier-core
// conform: phase=check
// `if var v = place[key]?` borrows an entry in place, so mutating `place`
// directly or via a closure while `v` is still used must be rejected.

fn bad_map_if_var_closure() Void {
	var m = Map[String, String]()
	m.add("k", "A".repeat(120))
	cb := fn() Void {
		void m.remove("k")
	}
	if var v = m["k"]? {
		cb()
		print(v)
	}
}

fn bad_map_if_var_direct() Void {
	var m = Map[String, String]()
	m.add("k", "A".repeat(120))
	if var v = m["k"]? {
		void m.remove("k")
		print(v)
	}
}

fn bad_list_if_var_direct() Void {
	var xs = ["A".repeat(120)]
	if var v = xs[0]? {
		void xs.pop()
		print(v)
	}
}
// expect-error: MS3000 13:9 cannot change `m` while `v` borrows it (mutable borrow, at 12:12); finish using `v` before this, or give `v` its own value by ending its initializer with `.clone()`
// expect-error: MS3000 22:14 cannot change `m` while `v` borrows it (mutable borrow, at 21:12); finish using `v` before this, or give `v` its own value by ending its initializer with `.clone()`
// expect-error: MS3000 30:14 cannot change `xs` while `v` borrows it (mutable borrow, at 29:12); finish using `v` before this, or give `v` its own value by ending its initializer with `.clone()`
