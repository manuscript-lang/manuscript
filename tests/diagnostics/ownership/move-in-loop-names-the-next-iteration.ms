// conform: tags=diagnostics,ownership,tier-core
// conform: phase=check
// A move inside a loop that a later statement also moves is first used again by the next iteration, so the error names that, not the use after the loop.
type Gate {
	name String
}

fn take(move g Gate) Void {
	print(g.name)
}

fn main() Void {
	gate := Gate("a")
	for k in [1, 2] {
		take(gate)
	}
	take(gate)
}
// expect-error: MS3000 15:14 `gate` is moved here but used again on the next loop iteration; a value has one owner, so move it only at its last use, borrow it where it is only read, or reorder so the move is last; pass `gate.clone()` only if a second owner is truly needed
