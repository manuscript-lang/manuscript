// conform: tags=ownership,records
// conform: phase=check
type View {
	text &String
}

type Holder {
	view View
}

enum Pair {
	Both(a, b String)
}

type Guard {
	label &String
}

fn move Guard.close() Void! {
	print(self.label)
	return ok(void)
}

fn via_if_var() Void {
	seed := "seed".clone()
	var outer = [Holder(View(seed))]

	if true {
		inner := "temporary".clone()
		if var h = outer[0]? {
			h.view = View(inner)
		}
	}

	print(outer[0].view.text)
}

fn via_destruct() Void {
	seed := "seed".clone()
	var out = View(seed)

	if true {
		[a, _] := ["inner one".clone(), "inner two".clone()]
		out = View(a)
	}

	print(out.text)
}

fn via_match_second_binding() Void {
	seed := "seed".clone()
	var out = View(seed)

	void match Pair.Both("first".clone(), "second".clone()) {
		Pair.Both(_, b) => {
			out = View(b)
			0
		}
	}

	print(out.text)
}

fn via_close_order() Void! {
	seed := "seed".clone()
	var g = Guard(seed)
	later := "dropped before close".clone()
	g = Guard(later)
	print(g.label)
	return ok(void)
}

fn main() Void! {
	via_if_var()
	via_destruct()
	via_match_second_binding()
	via_close_order()?
	return ok(void)
}
// expect-error: MS3000 31:13 this stores a value that looks at `inner` (bound at 29:9) in a place that is used after `inner` ends; declare the owner before the place that holds the view, or store `.clone()` of the part you need
// expect-error: MS3000 44:9 this stores a value that looks at `a` (bound at 43:10) in a place that is used after `a` ends; declare the owner before the place that holds the view, or store `.clone()` of the part you need
// expect-error: MS3000 56:13 this stores a value that looks at `b` (bound at 55:9) in a place that is used after `b` ends; declare the owner before the place that holds the view, or store `.clone()` of the part you need
// expect-error: MS3000 68:5 this stores a value that looks at `later` (bound at 67:5) in a `Closeable` value declared earlier in the same block, so `later` would drop before `close()` runs; declare `later` before the `Closeable` holder, or store `.clone()` of the part you need
