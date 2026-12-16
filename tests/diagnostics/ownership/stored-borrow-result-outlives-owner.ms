// conform: tags=ownership,lists,functions
// conform: phase=check
// conform: origin=design/proposals/stored-borrows-are-pointers.md
// A result cannot keep a borrow of a value the function owns, of a parameter without
// `hold`, or of a closure's parameter.
type Big {
	name String
	items List[Int]
}

type Holder {
	big &Big
}

fn closure_result() Void {
	var bigs = [Big("a", [1]), Big("b", [2])]
	refs := bigs.map(b => Holder(b))
	print(refs[0].big.name)
}

fn own_value_in_list() List[&Big] {
	b := Big("a", [1])
	var out List[&Big] = []
	out.append(b)
	return out
}

fn own_value_in_record() Holder {
	b := Big("a", [1])
	return Holder(b)
}

fn result_without_hold(xs &List[Big]) List[&Big] {
	var out List[&Big] = []
	out.append(xs[0])
	return out
}

fn main() Void {
	closure_result()

	big := Big("a", [1])
	print(own_value_in_list().length())
	print(own_value_in_record().big.name)
	print(result_without_hold([big]).length())
}
// expect-error: MS3000 17:27 returned value borrows from a parameter not marked `hold`; mark the source parameter `hold` or return `.clone()`
// expect-error: MS3000 25:5 returned borrow outlives its owner; return an owned value or borrow from a `hold` parameter
// expect-error: MS3000 30:5 returned borrow outlives its owner; return an owned value or borrow from a `hold` parameter
// expect-error: MS3000 36:5 returned value borrows from a parameter not marked `hold`; mark the source parameter `hold` or return `.clone()`
