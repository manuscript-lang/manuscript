// conform: tags=generics,diagnostics,scope-cleanup,tier-core
// conform: phase=check
type Res {
	name String
}

fn move Res.close() Void! {
	return ok(void)
}

type Cell[T] {
	v T
}

fn hold Cell[T].get() &T {
	return self.v
}

fn keep(r Res) Int {
	return r.name.length().to_int() or 0
}

fn main() Int {
	cell := Cell(v: Res(name: "x"))
	return keep(cell.get())
}
// expect-error: MS3000 25:12 cannot move value borrowed from `cell` into a new owner; call `.clone()` to copy it
