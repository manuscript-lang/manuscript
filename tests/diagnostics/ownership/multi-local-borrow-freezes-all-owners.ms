// conform: tags=ownership,tier-core
// conform: phase=check
// A borrow that can originate from multiple locals (via branches, look records,
// or closures) must keep every origin frozen while the borrow is live.
type Pair {
	x &String
	y &String
}

fn if_branch_first_owner(cond Bool) Void {
	var a = "  hello  "
	var b = "  world  "
	r := if cond { a.trim() } else { b.trim() }
	a = "replaced"
	print(r)
}

fn match_branch_first_owner(k Int) Void {
	var a = "  one  "
	var b = "  two  "
	var c = "  three  "
	r := match k {
		0 => a.trim()
		1 => b.trim()
		_ => c.trim()
	}
	a = "replaced"
	print(r)
}

fn look_record_first_owner() Void {
	var a = "  hello  "
	var b = "  world  "
	p := Pair(x: a, y: b)
	a = "replaced"
	print(p.x)
}

fn closure_first_owner() Void {
	var a = "  hello  "
	var b = "  world  "
	f := () => f"{a}|{b}"
	a = "replaced"
	print(f())
}

// expect-error: MS3000 14:5 cannot mutate `a` while a borrow of it is still live; finish using the borrow first, or clone before mutating
// expect-error: MS3000 27:5 cannot mutate `a` while a borrow of it is still live; finish using the borrow first, or clone before mutating
// expect-error: MS3000 35:5 cannot mutate `a` while a borrow of it is still live; finish using the borrow first, or clone before mutating
// expect-error: MS3000 43:5 cannot mutate `a` while a borrow of it is still live; finish using the borrow first, or clone before mutating
