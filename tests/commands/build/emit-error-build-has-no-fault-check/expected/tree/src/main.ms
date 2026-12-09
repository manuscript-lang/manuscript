// Building an Error makes an empty details map, which cannot fault: `check` has no
// unwinding test, so a caller's success path pays nothing for the failure path.
fn check(i Int) Int! {
	if i % 1000 == 999 { return error(Error("check failed")) }
	return ok(i)
}

fn main() Void {
	print(check(7).get_or(0))
}
