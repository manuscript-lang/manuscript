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
// expect-error: MS3000 21:13 this stores a value that looks at `b` (bound at 20:9) in a place that is used after `b` ends; declare the owner before the place that holds the view, or end the holder's use before the owner ends
// expect-error: MS3000 32:12 this stores a borrow of a value made at 32:26, which is gone when its block ends, in a place that is used after that; bind the value to a name that lives as long as the place that borrows it
// expect-error: MS3000 33:13 this stores a borrow of a value made at 33:20, which is gone when its block ends, in a place that is used after that; bind the value to a name that lives as long as the place that borrows it
// expect-error: MS3000 41:8 this stores a borrow of the parameter `b` in a place the caller keeps after the call; write `hold b` in the signature so the caller knows what borrows it
// expect-error: MS3000 53:9 this stores a value that looks at `b` (bound at 52:9) in a place that is used after `b` ends; declare the owner before the place that holds the view, or end the holder's use before the owner ends
// expect-error: MS3000 62:28 this stores a borrow of the closure's parameter `b` in `out`, which is used after the closure returns; store a borrow of the value where it is owned, such as in a `for` loop over its owner
