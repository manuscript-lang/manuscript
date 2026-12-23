// conform: tags=ownership,diagnostics,tier-core
// conform: phase=check
// Look-record borrow origin is preserved across owned/move parameters and
// generic functions, preventing dangling returns and mutation while borrowed.
type View {
	s &String
}

fn pass(v View) View {
	return v
}

fn id[T](x T) T {
	return x
}

fn dangling_pass() View {
	local := "hello " + "world"
	v := View(s: local)
	return pass(v)
}

fn dangling_id() View {
	local := "hello " + "world"
	v := View(s: local)
	return id(v)
}

fn mutate_while_borrowed_pass() Void {
	var s = "hello " + "world"
	v := View(s: s)
	v2 := pass(v)
	s = "overwritten"
	void v2.s
}

fn mutate_while_borrowed_id() Void {
	var s = "hello " + "world"
	v := View(s: s)
	v2 := id(v)
	s = "overwritten"
	void v2.s
}
