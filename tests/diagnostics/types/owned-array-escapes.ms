// conform: tags=testing,tier-core
// conform: phase=check
type Board {
	cells Array[String, 2]
}

fn make() Array[String, 2] => ["a", "b"]

fn main() Void {
	var held List[Array[String, 2]] = []
	print(held.length())
}
