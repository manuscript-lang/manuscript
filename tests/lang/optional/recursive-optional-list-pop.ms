// conform: tags=optional,lists,records
// conform: phase=run
// A list of a record's own optional pops a `Node?`: the element itself, null when the
// list is empty or the element is null.
type Node {
	key Int
	next Node?
}

fn main() Void {
	var nodes List[Node?] = [Node(7, Node(8, null)), null]
	last := nodes.pop()
	print(last == null)

	first := nodes.pop()

	if first != null {
		print(first.key)

		n := first.next
		if n != null { print(n.key) }
	}

	print(nodes.pop() == null)
}
