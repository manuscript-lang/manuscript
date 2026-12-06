// conform: tags=ownership,try-result,tier-core
// conform: phase=run
// conform: origin=bug bash: `x := r?` inside an `if` on a local Result of a heap payload failed with "partially moved on only some paths"
fn make(n Int) List[String]! {
	if n > 1 { return error(Error("big")) }
	return ok([f"item {n}"])
}

fn first_of(n Int, take Bool) String! {
	r := make(n)

	if take {
		rows := r?
		return ok(rows[0].clone())
	}

	return ok("skipped")
}

fn main() Void! {
	for n in [1, 2] {
		r := make(n)

		if r.is_ok() {
			rows := r?
			print(rows[0])
		}
	}

	print(first_of(1, true)?)
	print(first_of(1, false)?)
	print(f"{first_of(2, true)}")
	return ok()
}
// expect-exit: 0
// expect-stdout: item 1
// expect-stdout: item 1
// expect-stdout: skipped
// expect-stdout: error(Error(details: Map(), kind: null, message: big))
