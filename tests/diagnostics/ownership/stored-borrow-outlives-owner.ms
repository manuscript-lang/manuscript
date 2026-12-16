// conform: tags=ownership,lists,functions
// conform: phase=check
// conform: origin=design/proposals/stored-borrows-are-pointers.md
// A stored borrow cannot outlive what it points at: a shorter-lived name, a temporary,
// a parameter the caller was not told about, a closure's parameter, or a function's own
// value.
type Big {
	name String
	items List[Int]
}

type Holder {
	big &Big
}

fn owner_ends_first() Void {
	var out List[&Big] = []

	if true {
		b := Big("a", [1])
		out.append(b)
	}

	print(out[0].name)
}

fn temporaries() Void {
	var hs List[Holder] = []
	var out List[&Big] = []

	for i in 0..3 {
		hs.append(Holder(Big("a", [i])))
		out.append(Big("b", [i]))
	}

	print(hs[0].big.items)
	print(out[0].items)
}

fn add_without_hold(var hs &List[Holder], b &Big) Void {
	hs.append(Holder(b))
}

fn add(var hs &List[Holder], hold b &Big) Void {
	hs.append(Holder(b))
}

fn held_owner_ends_first() Void {
	var hs List[Holder] = []

	if true {
		b := Big("a", [1])
		add(hs, b)
	}

	print(hs[0].big.name)
}

fn closure_parameter() Void {
	var bigs = [Big("a", [1]), Big("b", [2])]
	var out List[&Big] = []
	bigs.for_each(b => out.append(b))
	print(out[0].name)
}

fn main() Void {
	owner_ends_first()
	temporaries()

	var hs List[Holder] = []
	big := Big("a", [1])
	add_without_hold(hs, big)
	held_owner_ends_first()
	closure_parameter()
}
// expect-error: MS3000 19:5 borrow `out` outlives its owner `b`; declare `b` in an outer scope or clone before storing
// expect-error: MS3000 32:12 cannot store a borrow of a temporary value into `hs`; bind the owner to a local variable first
// expect-error: MS3000 33:13 cannot store a borrow of a temporary value into `out`; bind the owner to a local variable first
// expect-error: MS3000 51:5 borrow `hs` outlives its owner `b`; declare `b` in an outer scope or clone before storing
