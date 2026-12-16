// conform: tags=ownership,tier-core
// conform: phase=check
// Assigning a list element to a `var` or a field gives it a new owner, so it needs `.clone()` like a constructor argument.
type Box {
	s String
}

fn last(xs &List[String]) String {
	var best = ""
	best = xs[xs.length() - 1]
	return best
}

fn boxed(xs &List[String]) Box {
	var b = Box("")
	b.s = xs[0]
	return b
}

fn main() Void {
	print(last(["a"]))
	print(boxed(["a"]).s)
}
// expect-error: MS3000 10:5 cannot move borrowed value `xs` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
// expect-error: MS3000 11:5 cannot return a borrowed value; call `.clone()` to return an owned copy, or mark the source parameter `hold`
// expect-error: MS3000 16:5 cannot move borrowed value `xs` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
// expect-error: MS3000 16:5 cannot mutate through a borrow of immutable `xs`; declare `xs` as `var` or pass `var`
// expect-error: MS3000 17:5 cannot return a borrowed value; call `.clone()` to return an owned copy, or mark the source parameter `hold`
