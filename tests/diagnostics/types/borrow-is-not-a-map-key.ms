// conform: tags=types,maps
// conform: phase=check
// conform: origin=design/proposals/stored-borrows-are-pointers.md
// A map or set owns its keys, so a borrow is not `Hashable`.
type Big {
	name String
}

fn Big.hash() Int {
	return self.name.hash()
}

fn Big.equals(other &Big) Bool {
	return self.name == other.name
}

fn main() Void {
	bigs := [Big("a"), Big("b")]
	var seen Set[&Big] = Set()
	var owned Set[Big] = Set()
	owned.add(bigs[0].clone())
	print(owned.length())
}
// expect-error: MS3021 19:14 &Big does not satisfy Hashable; a borrow cannot be a map key or a set element, because a map or set owns its keys; key by Big, or by an id
// expect-error: MS3021 19:26 &Big does not satisfy Hashable; a borrow cannot be a map key or a set element, because a map or set owns its keys; key by Big, or by an id
