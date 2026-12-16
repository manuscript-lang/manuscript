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
// expect-error: MS3000 6:20 cannot mutate or bind `var` to immutable borrow `counts`; declare `counts` as `var` or pass `var`
// expect-error: MS3000 9:19 cannot mutate or bind `var` to immutable borrow `names`; declare `names` as `var` or pass `var`
