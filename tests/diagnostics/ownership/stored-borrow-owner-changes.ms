// conform: tags=ownership,lists,maps
// conform: phase=check
// conform: origin=design/proposals/stored-borrows-are-pointers.md
// A stored borrow points at its owner, so the owner cannot change while the holder is
// in use.
type Big {
	name String
	items List[Int]
}

type Holder {
	big &Big
}

fn list_grows() Void {
	var bigs = [Big("a", [1]), Big("b", [2])]
	var out List[&Big] = []
	for b in bigs {
		out.append(b)
	}
	bigs.append(Big("c", [3]))
	print(out[0].name)
}

fn owner_reassigned() Void {
	var b = Big("a", [1])
	var hs List[Holder] = []
	hs.append(Holder(b))
	b = Big("c", [3])
	print(hs[0].big.name)
}

fn int_reassigned() Void {
	var x = 1
	var xs List[&Int] = []
	xs.append(x)
	x = 2
	print(xs[0])
}

fn map_entry_replaced() Void {
	var m = Map[String, Big]()
	m["a"] = Big("a", [1])

	h := Holder(m.values()[0])
	m["a"] = Big("b", [9])
	print(h.big.name)
}

fn next_turn_of_the_loop() Void {
	var bigs = [Big("a", [1]), Big("b", [2])]
	var out List[&Big] = []

	for i in 0..2 {
		bigs.append(Big("c", [3]))
		out.append(bigs[i])
	}

	print(out.length())
}

// A change that runs before the holder stores its borrow is fine.
fn change_then_store() Void {
	var bigs = [Big("a", [1])]
	var out List[&Big] = []
	bigs.append(Big("b", [2]))
	out.append(bigs[1])
	print(out[0].name)
}

fn main() Void {
	list_grows()
	owner_reassigned()
	int_reassigned()
	map_entry_replaced()
	next_turn_of_the_loop()
	change_then_store()
}
// expect-error: MS3000 21:10 cannot mutate `bigs` while a borrow of it is still live; finish using the borrow first, or clone before mutating
// expect-error: MS3000 29:5 cannot mutate `b` while a borrow of it is still live; finish using the borrow first, or clone before mutating
// expect-error: MS3000 46:5 cannot mutate `m` while a borrow of it is still live; finish using the borrow first, or clone before mutating
// expect-error: MS3000 55:14 cannot mutate `bigs` while a borrow of it is still live; finish using the borrow first, or clone before mutating
// expect-error: MS3000 66:10 cannot mutate `bigs` while a borrow of it is still live; finish using the borrow first, or clone before mutating
