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
// expect-error: MS3000 17:14 this call stores a borrow of `inner`, and a function value cannot say what keeps it; call the function or method by name
// expect-error: MS3000 20:10 this call stores a borrow of `bigs[..]`, and a function value cannot say what keeps it; call the function or method by name
