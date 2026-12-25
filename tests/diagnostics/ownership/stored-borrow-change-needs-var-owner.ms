// conform: tags=ownership,lists,maps
// conform: phase=check
// conform: origin=design/proposals/stored-borrows-are-pointers.md
// A change through a stored borrow changes the owner. It needs an owner declared `var`
// in the same function, and it conflicts with every other borrow of that owner.
type Big {
	name String
	items List[Int]
}

type Holder {
	big &Big
}

fn all(hold bigs &List[Big]) List[&Big] {
	var out List[&Big] = []
	for big in bigs {
		out.append(big)
	}
	return out
}

fn owner_not_var() Void {
	b := Big("a", [1])
	var h = Holder(b)
	h.big.items.append(7)
	print(b.items)
}

fn owner_outside(var vs &List[&Big]) Void {
	vs[0].items.append(1)
}

fn result_of_not_var() Void {
	bigs := [Big("a", [1]), Big("b", [2])]
	var refs = all(bigs)
	refs[1].items.append(9)
	print(bigs[1].items)
}

fn other_borrow_reads() Void {
	var b = Big("a", [1])
	var h = Holder(b)
	x := b.items
	h.big.items.append(7)
	print(x)
}

fn two_holders() Void {
	var m = Map[String, Big]()
	m["a"] = Big("a", [1])

	var one = m.values()
	two := m.values()
	one[0].items.append(7)
	print(two[0].items)
}

// The owner is `var` and nothing else borrows it: the change is allowed.
fn allowed() Void {
	var bigs = [Big("a", [1]), Big("b", [2])]
	var refs = all(bigs)
	refs[1].items.append(9)
	print(bigs[1].items)
}

fn main() Void {
	owner_not_var()

	var m = Map[String, Big]()
	m["a"] = Big("a", [1])

	var vs = m.values()
	owner_outside(vs)
	result_of_not_var()
	other_borrow_reads()
	two_holders()
	allowed()
}
// expect-error: MS3000 37:5 cannot mutate or bind `var` to immutable borrow `bigs`; declare `bigs` as `var` or pass `var`
// expect-error: MS3000 37:19 cannot mutate or bind `var` to immutable borrow `bigs`; declare `bigs` as `var` or pass `var`
// expect-error: MS3000 44:5 cannot move `b` while a borrow of it is still live; finish using the borrow first, or clone before moving
// expect-error: MS3000 55:18 cannot mutate `m` while a borrow of it is still live; finish using the borrow first, or clone before mutating
