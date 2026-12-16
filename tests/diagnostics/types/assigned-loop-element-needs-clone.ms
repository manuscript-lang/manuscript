// conform: tags=ownership,tier-core
// conform: phase=check
// An element of a list the loop only reads stays in the list: keeping it in a `var` or a new record needs `.clone()`.
type Box {
	s String
}

fn last(xs &List[String]) String? {
	var best String? = null
	for x in xs {
		best = x
	}
	return best
}

fn boxes(xs &List[String]) List[Box] {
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
// expect-error: MS3000 11:9 cannot move borrowed value `x` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
// expect-error: MS3000 13:5 cannot return a borrowed value; call `.clone()` to return an owned copy, or mark the source parameter `hold`
// expect-error: MS3000 19:20 cannot move borrowed value `x` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
