// conform: tags=interfaces,tier-core
// conform: phase=check
// A type with Indexed (at) but no IndexedSet (var fn set) rejects index assignment.

type ReadOnly {
	value Int
}

fn hold ReadOnly.at(index Int) &Int {
	return self.value
}

fn main() Void {
	var ro = ReadOnly(value: 7)
	ro[0] = 9
}
