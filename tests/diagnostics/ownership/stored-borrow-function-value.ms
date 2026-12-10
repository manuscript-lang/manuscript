// conform: tags=ownership,functions
// conform: phase=check
// conform: origin=design/proposals/stored-borrows-are-pointers.md
// A function type cannot say that a `var` argument keeps a borrow of a `hold` argument,
// so such a function is called by name.
type Big {
	name String
	items List[Int]
}

type Holder {
	big &Big
}

fn add(var out List[&Big], hold b Big) Void {
	out.append(b)
}

fn main() Void {
	var bigs = [Big("a", [1]), Big("b", [2])]
	var out List[&Big] = []
	f := add
	f(out, bigs[0])
	add(out, bigs[1])
	print(out[0].name)
}
// expect-error: MS3000 22:10 `add` stores a borrow of a `hold` argument in a `var` argument, and a function value cannot say that to its caller; call it directly
