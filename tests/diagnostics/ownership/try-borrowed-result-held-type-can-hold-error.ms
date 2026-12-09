// conform: tags=diagnostics,ownership
// conform: phase=check
// The signature decides whether `?` may move the error out of a borrowed result: a held
// `List[String]` can hold a `String` error, so the caller is asked for a copy without the
// callee's body being read. A held argument that cannot hold the error needs none.
fn first(hold xs List[String]) &String!String {
	if xs.length() == 0 {
		return error("empty")
	}
	return ok(xs[0])
}

fn row(hold xs List[List[Int]]) &List[Int]!String {
	if xs.length() == 0 {
		return error("empty")
	}
	return ok(xs[0])
}

fn relayed(names List[String]) String!String {
	text := first(names)?
	return ok(text.clone())
}

fn copied(names List[String]) String!String {
	text := first(names).clone()?
	return ok(text)
}

fn counted(rows List[List[Int]]) UInt!String {
	return ok(row(rows)?.length())
}
// expect-error: MS3000 21:13 the result of `first(..)` is a borrow of its arguments, so `?` cannot move its error out; take the error from an owner you can move, or handle it in place with `match`; `first(..).clone()?` relays a copy only as a last resort
