// conform: tags=testing,tier-core
// conform: phase=check
type Board {
	cells Array[String, 2]
}

fn main() Void {
	a := Board(cells: ["a" + "1", "b"])
	b := Board(cells: ["a" + "1", "b"])
	print(a == b)
}
