// A `?` on a Result whose ok value owns nothing finishes the Result: the ok path of `depth` drops nothing.
fn depth(n Int) Int! {
	if n < 0 { return error(Error(f"negative {n}")) }
	if n == 0 { return ok(0) }
	below := depth(n - 1)?
	return ok(below + 1)
}

fn main() Void! {
	print(depth(3)?)
}
