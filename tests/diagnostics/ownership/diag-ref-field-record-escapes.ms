// conform: tags=diagnostics,ownership,records,tier-core
// conform: phase=check
// conform: origin=design/proposals/borrowed-fields-and-looks.md
type Cursor {
	items &List[String]
	at Int
}

type Holder {
	cursor Cursor
}

fn make(names &List[String]) Cursor {
	return Cursor(names, 0)
}

fn keep(hold names &List[String]) Holder {
	return Holder(Cursor(names, 0))
}

fn copy(hold names &List[String]) Cursor {
	c := Cursor(names, 0)
	return c.clone()
}
// expect-error: MS3000 14:5 returned value borrows from a parameter not marked `hold`; mark the source parameter `hold` or return `.clone()`
// expect-error: MS3000 23:14 a type with a `&` field borrows from another owner and cannot be cloned; clone the specific field you need
