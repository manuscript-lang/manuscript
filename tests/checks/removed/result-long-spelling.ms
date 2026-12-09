// removed: Result[Int, Error]
// use: write T! instead
// fix: fn half(n Int) Int! {
fn half(n Int) Result[Int, Error] {
	if n % 2 != 0 { return error(Error("odd")) }
	return ok(n / 2)
}

fn main() Int {
	return half(4).get_or(0)
}
