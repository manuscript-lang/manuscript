// `if s := borrowing_call()` binds a view that cannot be moved or returned as
// owned, and value-producing `match` expressions that do not borrow places
// reject borrowed views in their arms.

fn get_res(hold xs List[String]) &String! {
	s := xs.first()
	if s == null { return error(Error("empty")) }
	return ok(s)
}

fn take_str(move s String) Int => s.length()

fn move_if_bind_view() Int {
	xs := ["alpha".repeat(20)]
	if s := get_res(xs) {
		return take_str(s) // expect-error: `s` is a view of another value, not an owner
	}
	return 0
}

fn return_if_bind_view() String {
	xs := ["alpha".repeat(20)]
	if s := get_res(xs) {
		return s // expect-error: `s` is a view of another value, not an owner
	}
	return "none"
}

fn mixed_match_expr(flag Bool) String {
	xs := ["alpha".repeat(20)]
	res := match flag {
		true => xs.first() or "d" // expect-error: `first` returns a reference into `xs`, which this position would keep
		false => "owned".repeat(20)
	}
	return res
}
