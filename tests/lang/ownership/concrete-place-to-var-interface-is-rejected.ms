// conform: tags=ownership,diagnostics
// conform: phase=check
// An interface holds a copy of a concrete value, so a `var` interface parameter could not change
// the place it was passed from. The call is rejected; it once crashed.
interface Counter {
	var fn bump() Void
}

type Tally {
	n Int
}

fn var Tally.bump() Void {
	self.n = self.n + 1
}

fn use(var counter &Counter) Void {
	counter.bump()
}

fn main() Void {
	var tally = Tally(n: 1)
	use(tally)
}
