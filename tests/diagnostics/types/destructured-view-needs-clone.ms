// conform: tags=ownership,tier-core
// conform: phase=check
// `[a, b] := xs` binds views of the parts of a list it does not take: a new owner needs `.clone()`.
type Box {
	s String
}

fn first_box(xs List[String]) Box {
	[a, _] := xs
	return Box(a)
}

fn local_box() Box {
	xs := ["a", "b"]
	[a, _] := xs
	return Box(a.clone())
}
// expect-error: MS3000 10:16 `a` is a view of another value, not an owner, and cannot be moved here; take the owner with `move`, or pass `a.clone()`
