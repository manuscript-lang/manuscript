// conform: tags=lists,tier-core
// conform: phase=check
// conform: origin=lent-collection-views
// `slice`, `keys` and `values` lend their receiver: keeping the result needs `.clone()`.
type Page {
	rows List[Int]
}

fn keep_rows(xs &List[Int]) Page {
	return Page(xs.slice(0, 2).get())
}

fn kept_keys(hold m &Map[String, Int]) &List[String] {
	return m.keys()
}

fn kept_values(hold m &Map[String, Int]) &List[&Int] {
	return m.values()
}

fn mutate_while_used(m &Map[String, Int]) UInt {
	var table = m.clone()
	names := table.keys()
	table["x"] = 1
	return names.length()
}
// expect-error: MS3000 10:12 cannot move value borrowed from `xs` into a new owner; call `.clone()` to copy it
// expect-error: MS3000 24:5 cannot mutate `table` while `names` still borrows it; finish using `names` first, or clone before mutating
