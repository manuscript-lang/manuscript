// conform: tags=ownership,tier-core
// conform: phase=check
// `if s := borrowing_call()` binds a view that cannot be moved or returned as
// owned, and value-producing `match` expressions that do not borrow places
// reject borrowed views in their arms.

fn get_res(hold xs List[String]) &String! {
	s := xs.first()
	if s == null { return error(Error("empty")) }

	return ok(s)
}

fn take_str(move s String) UInt => s.length()

fn move_if_bind_view() UInt {
	xs := ["alpha".repeat(20)]
	if s := get_res(xs) {
		return take_str(s)
	}

	return 0
}

fn return_if_bind_view() String {
	xs := ["alpha".repeat(20)]
	if s := get_res(xs) {
		return s
	}

	return "none"
}

fn mixed_match_expr(flag Bool) String {
	xs := ["alpha".repeat(20)]

	res := match flag {
		true => xs.first() or "d"
		false => "owned".repeat(20)
	}

	return res
}
// expect-error: MS3000 38:20 `first` returns a reference into `xs`, which this position would keep; use it in place, `move` the owner instead, or store `.clone()` of it only as a last resort
// expect-error: MS3000 19:25 `s` is a view of another value, not an owner, and cannot be moved here; take the owner with `move` (the caller moves it at its last use), or keep it a borrow and read it in place; `s.clone()` is the last resort
// expect-error: MS3000 28:16 `s` is a view of another value, not an owner, and cannot be moved here; take the owner with `move` (the caller moves it at its last use), or keep it a borrow and read it in place; `s.clone()` is the last resort
