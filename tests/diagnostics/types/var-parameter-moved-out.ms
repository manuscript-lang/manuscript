// conform: tags=testing,tier-core
// conform: phase=check
fn rewrap(var xs &List[Int]) Void {
	// Binding the caller's value elsewhere moves it out of the parameter.
	old := xs
	xs = [old.length().to_int() or 0]
}

export fn main() Int {
	var xs = [1, 2, 3]
	rewrap(xs)
	return xs[0] - 1
}
// expect-error: MS3000 6:5 cannot alias `var` parameter `xs` before reassigning it; clone it or mutate `xs` in place
