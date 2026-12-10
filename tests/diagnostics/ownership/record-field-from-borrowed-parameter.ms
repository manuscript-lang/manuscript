// conform: tags=ownership,tier-core
// conform: phase=check
// A borrowed parameter handed to a record constructor is copied unless the source says
// `.clone()` or the parameter is `move`.
type Box {
	items List[Int]
}

fn wrap(xs &List[Int]) Box {
	return Box(xs)
}

fn main() Void {
	print(wrap([1, 2]).items.length())
}
// expect-error: MS3000 10:16 `xs` is a borrow, not an owner, so it cannot be passed where the callee takes its argument; write that parameter `&T` to read it in place, or make `xs` a by-value parameter here
