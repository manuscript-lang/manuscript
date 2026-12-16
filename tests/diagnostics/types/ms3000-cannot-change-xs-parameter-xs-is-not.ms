// conform: tags=diagnostics
// conform: phase=check
fn f(xs &List[Int], o Int?) Void {
	var n = 0

	match o {
		v => {
			n = v
			xs.set(index: 0, value: 5)
		}
		null => {
			n = 2
		}
	}

	xs.append(n)
}
// expect-error: MS3000 16:8 cannot pass borrow of immutable `xs` to a `var` parameter; declare `xs` as `var` or pass `var`
// expect-error: MS3000 9:16 cannot pass borrow of immutable `xs` to a `var` parameter; declare `xs` as `var` or pass `var`
