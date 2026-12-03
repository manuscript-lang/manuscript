// conform: tags=optional,records
// conform: phase=run
// A record whose optional field holds its own type (a tree, a linked list) is stored in
// a heap block: built, mutated through the optional, read back, and returned by
// `Map.get` and `List.pop`.
type Node {
	key Int
	left, right Node?
}

type Link {
	name String
	next Link?
}

fn var Node.insert(key Int) Void {
	if key == self.key { return }

	if key < self.key {
		if self.left == null {
			self.left = Node(key, null, null)
			return
		}

		self.left?.insert(key)
		return
	}

	if self.right == null {
		self.right = Node(key, null, null)
		return
	}

	self.right?.insert(key)
}

fn Node.count() Int {
	var total = 1
	l := self.left
	if l != null { total += l.count() }

	r := self.right
	if r != null { total += r.count() }
	return total
}

fn Link.length() Int {
	n := self.next
	if n == null { return 1 }

	return 1 + n.length()
}

fn main() Void {
	var root = Node(50, null, null)
	for k in [30, 70, 20, 40, 60, 80, 30] {
		root.insert(k)
	}
	print(root.count())

	var by_key Map[Int, Node] = Map[Int, Node]()
	by_key[1] = Node(1, null, null)

	hit := by_key.get(1)
	if hit != null { print(hit.key) }
	print(by_key.get(2) == null)

	var nodes List[Node] = [Node(7, null, null)]
	first := nodes.pop()
	if first != null { print(first.key) }
	print(nodes.pop() == null)

	chain := Link("a", Link("b", Link("c", null)))
	print(chain.length())
}
