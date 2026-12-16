// conform: tags=testing,tier-core
// conform: phase=check
fn main() Void {
	var xs = [1, 2]
	xs.for_each((var n) => xs.append(n))
}
// expect-error: MS3000 5:8 callable argument mutates `xs` which is also borrowed in the same call; avoid mutating `xs` during the call
// expect-error: MS3000 5:8 argument overlaps with mutated `xs` in the same call; avoid borrowing and mutating `xs` together
