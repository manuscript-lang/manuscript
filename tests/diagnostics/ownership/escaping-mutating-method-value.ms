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
// expect-error: MS3000 18:15 this method value changes `xs`, so it cannot be returned, stored or passed to a moving parameter; keep it local, or write a closure that returns a new value instead of changing `xs`
// expect-error: MS3000 23:14 this method value changes `c`, so it cannot be returned, stored or passed to a moving parameter; keep it local, or write a closure that returns a new value instead of changing `c`
// expect-error: MS3000 28:13 this method value changes `xs`, so it cannot be returned, stored or passed to a moving parameter; keep it local, or write a closure that returns a new value instead of changing `xs`
// expect-error: MS3000 34:16 this method value changes `xs`, so it cannot be returned, stored or passed to a moving parameter; keep it local, or write a closure that returns a new value instead of changing `xs`
