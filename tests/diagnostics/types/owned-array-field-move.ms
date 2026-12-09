// conform: tags=testing,tier-core
// conform: phase=check
type Board {
	cells Array[String, 2]
}

fn main() Void {
	b := Board(cells: ["a" + "1", "b" + "2"])
	c := Board(cells: b.cells)
	print(c.cells[0])
}
