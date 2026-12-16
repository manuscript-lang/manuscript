// conform: tags=ownership,functions,lists
// conform: phase=check
// conform: origin=design/proposals/stored-borrows-are-pointers.md
// A call through a function value cannot store a borrow of its argument: nothing says
// what keeps it.
type Big {
	name String
}

fn main() Void {
	var bigs = [Big("a"), Big("b")]
	var refs List[&Big] = []
	keep := refs.append

	if true {
		inner := Big("inner")
		keep(inner)
	}

	keep(bigs[0])
	refs.append(bigs[1])
	print(refs[0].name)
}
// expect-error: MS3000 20:5 cannot store a borrow of `bigs` through a function value; call the function or method by name
// expect-error: MS3000 17:9 cannot store a borrow of `inner` through a function value; call the function or method by name
