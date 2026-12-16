// conform: tags=diagnostics
// conform: phase=check
fn f(counts &Map[String, Int], names &List[String], found Int?) Void {
	match found {
		n => {
			counts.add(key: "a", value: n)
		}
		null => {
			names.append("x")
		}
	}
}
// expect-error: MS3000 6:20 cannot pass borrow of immutable `counts` to a `var` parameter; declare `counts` as `var` or pass `var`
// expect-error: MS3000 9:19 cannot pass borrow of immutable `names` to a `var` parameter; declare `names` as `var` or pass `var`
