// `x.equals(v)` on an `Int` in generic code is the compare `==` makes, not a call of the shape walker.
fn has[T Equal](xs &List[T], v &T) Bool {
	for x in xs {
		if x.equals(v) { return true }
	}
	return false
}

fn main() Void {
	if has([1, 2], 2) { print("found") }
}
