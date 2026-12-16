// conform: tags=scope-cleanup,diagnostics,tier-core
// conform: phase=check
type Gate {
	name String
}

fn move Gate.close() Void! {
	return ok()
}

fn main() Void! {
	gate := Gate("a")
	gate.close()?
	gate.close()?
}
// expect-error: MS3000 14:10 `gate` was already moved; clone it before moving, borrow it instead, or stop using it after the move
