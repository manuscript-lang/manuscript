// conform: tags=ownership,records
// conform: phase=check
type View {
	items &List[String]
}

fn make(prefix String, n Int) List[String] {
	var out = List[String]()
	for i in 0..n {
		out.append(f"{prefix}{i}")
	}
	return out
}

fn counter() fn() String {
	owner := make("item", 5)
	view := View(owner)
	return fn() String {
		return view.items[0]
	}
}

fn main() Void {
	next := counter()
	print(next())
}
// expect-error: MS3000 18:12 this closure outlives the statement but captures `view`, which looks at a value another binding owns; keep the closure local so it borrows, or take the value by `move` into the closure; capture a `.clone()` of the part only as a last resort
