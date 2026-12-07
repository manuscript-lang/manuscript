// conform: tags=testing,tier-core
// conform: phase=check
test "an if var entry cannot be written back by hand while it borrows the place" {
	var m = {"a": 1}

	if var v = m["a"]? {
		v += 5
		m["a"] = v
	}

	var l = [1, 2]

	if var x = l[0]? {
		x = 9
		l[0] = x
	}
}
// expect-error: MS3000 8:9 cannot change `m` while `v` borrows it (mutable borrow, at 6:12); finish using `v` before this, or give `v` its own value by ending its initializer with `.clone()`
// expect-error: MS3000 15:9 cannot change `l` while `x` borrows it (mutable borrow, at 13:12); finish using `x` before this, or give `x` its own value by ending its initializer with `.clone()`
