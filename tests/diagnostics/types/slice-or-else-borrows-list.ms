// conform: tags=testing,tier-core
// conform: phase=check
// `or_else` takes its receiver, and a lent slice is not its to give.
export fn main() Void! {
	var xs = [1, 2, 3, 4]
	ys := xs.slice(0, 2).or_else(e => ok([]))
	xs.append(5)
	print(ys)
}
// expect-error: MS3000 6:14 `slice` borrows `xs`, which this position would keep; use it in place, `move` the owner instead, or store `.clone()` of it only as a last resort
// expect-error: MS3000 7:5 cannot change `xs` while `ys` borrows it (binding of a part of it, at 6:5); finish using `ys` before this, or reorder so the change comes after its last use; end its initializer with `.clone()` only if it needs its own value
