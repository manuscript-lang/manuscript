// conform: tags=records,tier-core
// conform: phase=run
// conform: origin=only a bundled type's own drop runs when a value's life ends; a program's drop is an ordinary method
type Mine {
	n Int
}

fn var Mine.drop() Void {
	print("drop ran")
}

fn main() Void {
	var m = Mine(1)
	c := m.clone()
	print(c.n)
	m.drop()
}
// expect-exit: 0
// expect-stdout: 1
// expect-stdout: drop ran
