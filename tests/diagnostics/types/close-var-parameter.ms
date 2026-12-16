// conform: tags=scope-cleanup,diagnostics,tier-core
// conform: phase=check
type Gate {
	name String
}

fn move Gate.close() Void! {
	return ok()
}

fn shut(var gate &Gate) Void! {
	return gate.close()
}
// expect-error: MS3000 12:17 cannot move borrowed value `gate` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
