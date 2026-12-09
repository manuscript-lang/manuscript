// conform: tags=diagnostics,mutation,maps,tier-core
// conform: phase=check
// conform: origin=issue 2181
fn held() UInt {
	var m = Map[String, List[Int]]()
	m.add("a", [1, 2, 3])

	x := m.get("a")
	m.remove("a")
	return (x or []).length()
}
// expect-error: MS3000 9:5 cannot change `m` while `x` borrows it (binding of a part of it, at 8:5); finish using `x` before this, or reorder so the change comes after its last use; end its initializer with `.clone()` only if it needs its own value
