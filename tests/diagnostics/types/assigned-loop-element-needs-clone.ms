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
// expect-error: MS3000 11:16 `x` is a borrow, not an owner, so it cannot be passed where the callee takes its argument; write that parameter `&T` to read it in place, or make `x` a by-value parameter here
// expect-error: MS3000 19:24 `x` is a borrow, not an owner, so it cannot be passed where the callee takes its argument; write that parameter `&T` to read it in place, or make `x` a by-value parameter here
