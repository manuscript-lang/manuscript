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
// expect-exit: 0
