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
// expect-error: MS3000 9:7 cannot mutate `m` while `x` still borrows it; finish using `x` first, or clone before mutating
