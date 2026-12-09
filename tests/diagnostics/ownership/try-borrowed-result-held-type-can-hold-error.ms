// conform: tags=diagnostics,ownership
// conform: phase=check
// The signature decides whether `?` may move the error out of a borrowed result: the
// failure is always an `Error`, so only a held argument whose type can hold an `Error`
// (here a `List[Error]`) asks the caller for a copy, without the callee's body being
// read. A held argument that cannot hold an `Error` needs none.
fn first(hold xs List[Error]) &Error! {
	if xs.length() == 0 {
		return error(Error("empty"))
	}
	return ok(xs[0])
}

fn row(hold xs List[List[Int]]) &List[Int]! {
	if xs.length() == 0 {
		return error(Error("empty"))
	}
	return ok(xs[0])
}

fn relayed(failures List[Error]) String! {
	failure := first(failures)?
	return ok(failure.message.clone())
}

fn copied(failures List[Error]) String! {
	failure := first(failures).clone()?
	return ok(failure.message.clone())
}

fn counted(rows List[List[Int]]) UInt! {
	return ok(row(rows)?.length())
}
// expect-error: MS3000 22:16 the result of `first(..)` is a borrow of its arguments, so `?` cannot move its error out; take the error from an owner you can move, or handle it in place with `match`; `first(..).clone()?` relays a copy only as a last resort
