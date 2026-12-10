// conform: tags=ownership,functions
// conform: phase=check
// conform: origin=design/proposals/stored-borrows-are-pointers.md
// A function type cannot say what keeps a borrow of an argument, so a function or
// method that stores one is called by name.
type Big {
	name String
	items List[Int]
}

type Holder {
	big &Big
}

fn add(var out &List[&Big], hold b &Big) Void {
	out.append(b)
}

type Bag {
	items List[&Big]
}

fn var Bag.add(hold big &Big) Void {
	self.items.append(big)
}

fn method_values() Void {
	var bigs = [Big("a", [1]), Big("b", [2])]
	var bag = Bag([])
	bag.add(bigs[0])

	put := bag.add
	put(bigs[1])
	print(bag.items.length())
}

fn main() Void {
	method_values()

	var bigs = [Big("a", [1]), Big("b", [2])]
	var out List[&Big] = []
	f := add
	f(out, bigs[0])
	add(out, bigs[1])
	print(out[0].name)
}
// expect-error: MS3000 32:16 `bag.add` stores a borrow of a `hold` argument in `bag`, and a function value cannot say that to its caller; call it directly
// expect-error: MS3000 42:10 `add` stores a borrow of a `hold` argument in a `var` argument, and a function value cannot say that to its caller; call it directly
