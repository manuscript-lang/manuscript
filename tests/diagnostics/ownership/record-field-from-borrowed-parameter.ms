// conform: tags=ownership,tier-core
// conform: phase=check
// A borrowed parameter handed to a record constructor is copied unless the source says
// `.clone()` or the parameter is `move`.
type Box {
	items List[Int]
}

fn wrap(xs List[Int]) Box {
	return Box(xs)
}

fn main() Void {
	print(wrap([1, 2]).items.length())
}
// expect-error: MS3000 10:16 `xs` is a view of another value, not an owner, and cannot be moved here; take the owner with `move` (the caller moves it at its last use), or keep it a borrow and read it in place; `xs.clone()` is the last resort
