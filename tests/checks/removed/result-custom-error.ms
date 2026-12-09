// removed: Int!String
// use: a result's failure is always Error
// fix: none: the body builds the failure, so the Error is written by hand
fn half(n Int) Int!String {
	if n % 2 != 0 { return error("odd") }
	return ok(n / 2)
}

fn main() Int {
	return half(4).get_or(0)
}
