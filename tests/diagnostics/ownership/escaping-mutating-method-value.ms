// conform: tags=ownership,tier-core
// conform: phase=check
// A bound method value that changes its receiver (`xs.pop`, `c.inc`) shares
// its receiver's slot and must not escape via return, storage, or a binding
// that leaves the function.

type Counter {
	n Int
}

fn var Counter.inc() Int {
	self.n += 1
	return self.n
}

fn bad_native_return() fn() String? {
	var xs = ["A".repeat(120)]
	return xs.pop
}

fn bad_user_return() fn() Int {
	var c = Counter(0)
	return c.inc
}

fn bad_via_binding() fn() String? {
	var xs = ["A".repeat(120)]
	f := xs.pop
	return f
}

fn bad_stored_in_list() List[fn() String?] {
	var xs = ["A".repeat(120)]
	return [xs.pop]
}
// expect-error: MS3000 18:5 escaping method value cannot borrow `xs`; move `xs` at its last use or wrap in a closure
// expect-error: MS3000 18:5 returned borrow outlives its owner; return an owned `.clone()` instead
// expect-error: MS3000 23:5 escaping method value cannot borrow `c`; move `c` at its last use or wrap in a closure
// expect-error: MS3000 23:5 returned borrow outlives its owner; return an owned `.clone()` instead
// expect-error: MS3000 28:5 escaping method value cannot borrow `xs`; move `xs` at its last use or wrap in a closure
// expect-error: MS3000 29:5 returned borrow outlives its owner; return an owned `.clone()` instead
// expect-error: MS3000 34:5 escaping method value cannot borrow `xs`; move `xs` at its last use or wrap in a closure
