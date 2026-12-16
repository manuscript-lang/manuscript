// conform: tags=ownership,interfaces,tier-core
// conform: phase=check
// An interface operation with a `&T` result returns the address of a part of the value
// behind the interface. A `var` bound to it changes that value in place, so the owner
// must be `var`, as for a method called on the type itself.

type Box {
	items List[Int]
}

interface Lister {
	hold fn list() &List[Int]
}

fn hold Box.list() &List[Int] => self.items

fn read_only(l &Lister) Void {
	var xs = l.list()
	xs.append(1)
}

fn changes(var l &Lister) Void {
	var xs = l.list()
	xs.append(1)
}

fn main() Void {
	var l Lister = Box([1])
	changes(l)
	read_only(l)
	print(l.list())
}
// expect-error: MS3000 18:5 cannot mutate or bind `var` to immutable borrow `l`; declare `l` as `var` or pass `var`
// expect-error: MS3000 19:8 cannot mutate or bind `var` to immutable borrow `l`; declare `l` as `var` or pass `var`
