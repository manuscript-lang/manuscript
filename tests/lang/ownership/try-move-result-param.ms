// conform: tags=ownership,try-result,tier-core
// conform: phase=run
// `?` on a `move` Result parameter owns the Result and can propagate its error (#7547).
fn abs_of(move r Int!) Int! {
	v := r?
	return ok(v.abs())
}

fn relay_text(move r String!) String! {
	s := r?
	return ok(f"got:{s}")
}

fn main() Void {
	print(abs_of(ok(-3)).get_or(0))

	err_res := abs_of(error(Error("bad")))
	print(if err_res.is_error() { err_res.err().message.clone() } else { "ok" })
	print(relay_text(ok("hi")).get_or(""))

	err_str := relay_text(error(Error("nope")))
	print(if err_str.is_error() { err_str.err().message.clone() } else { "ok" })
}
