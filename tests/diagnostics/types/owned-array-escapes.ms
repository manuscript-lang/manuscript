// conform: tags=testing,tier-core
// conform: phase=check
type Board {
	cells Array[String, 2]
}

fn main() Void {
	var held List[Array[String, 2]] = []
	print(held.length())
}
