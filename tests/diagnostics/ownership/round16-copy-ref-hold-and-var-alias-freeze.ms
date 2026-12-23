// conform: tags=ownership,tier-core
// conform: phase=check
// Regression tests for:
// 1. Returning `&T` (including Copy `T` like `&Int` and `&Int?`) borrowed from a
//    non-`hold` parameter or local variable must be rejected.
// 2. Taking an immutable borrow/read while a `var` alias is live, or mutating through
//    a `var` alias while a borrow of its underlying owner is live, must be rejected.

type Box {
	n Int
	items List[Int]
	other List[Int]
}

type Pair {
	a, b Int
}

fn hold Box.list() &List[Int] {
	return self.items
}

fn bad_box_ref(b &Box) &Int {
	return b.n
}

fn bad_pair_ref(p &Pair) &Int {
	return p.a
}

fn bad_box_opt_ref(b &Box) &Int? {
	return b.n
}

fn bad_elem_ref(var xs &List[Int]) &Int {
	return xs[0]
}

fn bad_local_elem_ref() &Int {
	var xs = [1, 2, 3]
	return xs[0]
}

fn ok_box_ref(hold b &Box) &Int {
	return b.n
}

fn bad_imm_read_during_var_alias() UInt {
	var b = Box(n: 1, items: [1, 2], other: [3])
	var xs = b.list()
	ys := b.items
	xs.append(4)
	return ys.length() + xs.length()
}

fn bad_mutate_var_alias_while_owner_borrowed() UInt {
	var b = Box(n: 1, items: [1, 2], other: [3])
	ys := b.list()
	var xs = b.items
	xs.append(5)
	return ys.length() + xs.length()
}
