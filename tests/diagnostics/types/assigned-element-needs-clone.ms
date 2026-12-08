// conform: tags=ownership,tier-core
// conform: phase=check
// Assigning a list element to a `var` or a field gives it a new owner, so it needs `.clone()` like a constructor argument.
type Box {
	s String
}

fn last(xs List[String]) String {
	var best = ""
	best = xs[xs.length() - 1]
	return best
}

fn boxed(xs List[String]) Box {
	var b = Box("")
	b.s = xs[0]
	return b
}

fn main() Void {
	print(last(["a"]))
	print(boxed(["a"]).s)
}
// expect-error: MS3000 10:12 `xs[xs.length() - 1]` belongs to `xs`, so a new owner would get a hidden copy; use it in place, or write `xs[xs.length() - 1].clone()` only if a second owner is truly needed
// expect-error: MS3000 16:11 `xs[0]` belongs to `xs`, so a new owner would get a hidden copy; use it in place, or write `xs[0].clone()` only if a second owner is truly needed
