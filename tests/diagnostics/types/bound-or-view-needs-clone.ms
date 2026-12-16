// conform: tags=ownership,tier-core
// conform: phase=check
// `v := xs.first() or d` is a view of the element: a new owner needs `.clone()`.
type Box {
	s String
}

fn first_box(xs &List[String]) Box {
	v := xs.first() or "none"
	return Box(v)
}
// expect-error: MS3000 10:12 cannot move borrowed value `v` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
