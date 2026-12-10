// conform: tags=ownership,functions,lists,tier-core
// conform: phase=run
// conform: origin=design/proposals/stored-borrows-are-pointers.md
// A function keeps a borrow of a `hold` parameter in its result or in a `var`
// parameter, and the caller's value is what the borrow points at.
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

fn ends(hold bigs &List[Big], want Bool) List[&Big] {
	if not want {
		return []
	}
	return [bigs[0], bigs[bigs.length() - 1]]
}

fn wrap(hold big &Big) Holder {
	holder := Holder(big)
	return holder
}

fn add(var out &List[&Big], hold big &Big) Void {
	out.append(big)
}

fn names(bigs &List[&Big]) String {
	return bigs.map(big => big.name.clone()).join("")
}

fn main() Void {
	var bigs = [Big("a", [1]), Big("b", [2]), Big("c", [3])]
	print(names(all(bigs)))
	print(names(ends(bigs, true)))
	print(ends(bigs, false).length())
	print(wrap(bigs[1]).big.items)

	var out List[&Big] = []
	for big in bigs {
		add(out, big)
	}
	add(out, bigs[0])
	print(names(out))

	var refs = all(bigs)
	refs[2].items.append(9)
	print(bigs[2].items)
}
// expect-exit: 0
// expect-stdout: abc
// expect-stdout: ac
// expect-stdout: 0
// expect-stdout: [2]
// expect-stdout: abca
// expect-stdout: [3, 9]
