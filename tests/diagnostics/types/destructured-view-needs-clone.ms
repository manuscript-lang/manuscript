// conform: tags=ownership,tier-core
// conform: phase=check
// `[a, b] := xs` binds views of the parts of a list it does not take: a new owner needs `.clone()`.
// A `var` cannot copy an interface parameter, which has no `.clone()`.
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

interface Shape {
	fn area() Float
}

fn doubled(shape Shape) Float {
	var mine = shape
	return mine.area() * 2.0
}
// expect-error: MS3000 11:16 `a` is a view of another value, not an owner, and cannot be moved here; take the owner with `move`, or pass `a.clone()`
// expect-error: MS3000 25:16 `var mine` cannot take `shape`: the caller keeps it, and a `var` is a value of its own; it has no `.clone()`, so use `shape` in place, or take it with a `move` parameter
