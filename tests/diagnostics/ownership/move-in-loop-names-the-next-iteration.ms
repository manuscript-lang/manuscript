// conform: tags=diagnostics,ownership,tier-core
// conform: phase=check
// A move inside a loop that a later statement also moves is first used again by the next iteration, so the error names that, not the use after the loop.
type Gate {
	name String
}

fn take(g Gate) Void {
	print(g.name)
}

fn main() Void {
	gate := Gate("a")
	for k in [1, 2] {
		take(gate)
	}
	take(gate)
}
// expect-error: MS3000 17:5 `gate` was already moved; clone it before moving, borrow it instead, or stop using it after the move
// expect-error: MS3000 15:9 `gate` was already moved; clone it before moving, borrow it instead, or stop using it after the move
