// conform: tags=diagnostics,tier-core
// conform: phase=check
fn run(w &String) Map[String, UInt] {
	var m = Map[String, UInt]()
	k := w.clone()
	m[k] = k.length()
	print(k)
	return m
}
// expect-error: MS3000 7:5 `k` was already moved; clone it before moving, borrow it instead, or stop using it after the move
