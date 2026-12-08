// conform: tags=ownership,tier-core
// conform: phase=check
// An element of a list the loop only reads stays in the list: keeping it in a `var` or a new record needs `.clone()`.
type Box {
	s String
}

fn last(xs List[String]) String? {
	var best String? = null
	for x in xs {
		best = x
	}
	return best
}

fn boxes(xs List[String]) List[Box] {
	var out List[Box] = []
	for x in xs {
		out.append(Box(x))
	}
	return out
}

fn main() Void {
	print(last(["a"]) or "-")
	print(boxes(["a"]).length())
}
// expect-error: MS3000 11:16 `x` is a view of another value, not an owner, and cannot be moved here; take the owner with `move` (the caller moves it at its last use), or keep it a borrow and read it in place; `x.clone()` is the last resort
// expect-error: MS3000 19:24 `x` is a view of another value, not an owner, and cannot be moved here; take the owner with `move` (the caller moves it at its last use), or keep it a borrow and read it in place; `x.clone()` is the last resort
