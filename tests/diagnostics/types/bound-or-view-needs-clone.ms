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
// expect-error: MS3000 10:16 `v` is a borrow, not an owner, so it cannot be passed where the callee takes its argument; write that parameter `&T` to read it in place, or make `v` a by-value parameter here
