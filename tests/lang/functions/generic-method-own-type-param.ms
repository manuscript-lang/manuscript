// conform: tags=functions,generics,tier-core
// conform: phase=run
import panic from "@std/core.ms"

type Counter {
	hits Int
}

fn var Counter.rotate[T](move values List[T]) List[T] {
	var out = values
	var index = out.length() - 1

	while index > 0 {
		self.hits += 1
		out.swap(index, index - 1)
		index -= 1
	}

	return out
}

fn Counter.size_of[T](values List[T]) Int {
	return values.length()
}

fn main() Void {
	var c = Counter(hits: 0)
	ints := c.rotate([1, 2, 3, 4])
	words := c.rotate(["a", "b"])
	if ints != [4, 1, 2, 3] { panic(f"ints {ints}") }
	if words != ["b", "a"] { panic(f"words {words}") }
	if c.size_of(
		[1.5, 2.5, 3.5]
	) != 3 { panic("size") }
	if c.hits != 4 { panic(f"hits {c.hits}") }
}
