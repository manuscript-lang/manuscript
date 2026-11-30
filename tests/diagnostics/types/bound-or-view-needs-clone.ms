// conform: tags=ownership,tier-core
// conform: phase=check
// `v := xs.first() or d` is a view of the element: a new owner needs `.clone()`.
type Box {
	s String
}

fn first_box(xs List[String]) Box {
	v := xs.first() or "none"
	return Box(v)
}
// expect-error: MS3000 10:16 `v` is a view of another value, not an owner, and cannot be moved here; take the owner with `move`, or pass `v.clone()`
