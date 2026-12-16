// conform: tags=diagnostics,mutation
// conform: phase=check
type Counter {
	count Int
}

fn Counter.bump() Void {
	self.count += 1
}
// expect-error: MS3000 8:5 cannot mutate field of immutable `self`; write `fn var` in the method declaration
