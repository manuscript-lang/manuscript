// conform: tags=optional,lists,maps
// conform: phase=run
// A list or map of optionals answers an optional: `pop` and `get` give the element or
// value itself, and a stored null reads as absent.
fn main() Void {
	var xs List[Int?] = [5, null]
	last := xs.pop()
	print(last == null)

	first := xs.pop()
	print(first == null)
	if first != null { print(first) }

	var m Map[Int, Int?] = Map[Int, Int?]()
	m[1] = 7
	m[2] = null

	a := m.get(1)
	b := m.get(2)
	c := m.get(3)
	print(a == null)
	print(b == null)
	print(c == null)
}
