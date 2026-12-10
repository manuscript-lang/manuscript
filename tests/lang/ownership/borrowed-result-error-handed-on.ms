// conform: tags=ownership,tier-core
// conform: phase=run
// A `&` result owns its error, so a function that hands on the whole result of a
// parameter it only borrows gives the caller a copy of the error, and the caller's own
// error stays whole.
fn forward(hold source &Int!) &Int! {
	return source
}

fn main() Void {
	n := 5
	source Int! := error(Error(f"source {n}", kind: "ECAUSE", details: {"id": "first"}))
	handed := forward(source)
	print(handed.err().kind)
	print(handed.err().details["id"])
	print(source.err().message)
}
