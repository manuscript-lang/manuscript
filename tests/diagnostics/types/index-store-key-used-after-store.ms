// conform: tags=diagnostics,tier-core
// conform: phase=check
fn run(w String) Map[String, UInt] {
	var m = Map[String, UInt]()
	k := w.clone()
	m[k] = k.length()
	print(k)
	return m
}
// expect-error: MS3000 6:7 `k` is moved here but used again at 7:11; a value has one owner, so move it only at its last use, borrow it where it is only read, or reorder so the move is last; pass `k.clone()` only if a second owner is truly needed
