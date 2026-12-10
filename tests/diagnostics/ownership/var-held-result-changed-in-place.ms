// conform: tags=ownership,tier-core
// conform: phase=check
// A `var` bound to a call that returns `&T` names the part itself, so a change through
// it reaches the owner (issues 8691, 8750). A result that comes back as a value has no
// place behind it and still rejects the change: a call through a function value, and
// a part inside a nullable (issue 8752). Assigning the variable
// anew stays legal.

type Item {
	n Int
	name String
}

type Box {
	a Item
	items List[Int]
}

fn hold Box.pick() &Item {
	return self.a
}

fn hold Box.list() &List[Int] {
	return self.items
}

fn items_of(hold b &Box) &List[Int] {
	return b.items
}

fn through_record(var bx &Box) Void {
	var m = bx.pick()
	m.n += 5
}

fn through_value(var b &Box, f fn(hold &Box) &List[Int]) Void {
	var xs = f(b)
	xs.append(1)
}

fn bump(var xs &List[Int]) Void {
	xs.append(1)
}

fn through_argument(var b &Box) Void {
	var xs = items_of(b)
	bump(xs)
}

fn through_if(var grid &List[Item]) Void {
	if var l = grid.first() {
		l.n += 7
	}
}

fn reassign(a, b &Box) UInt {
	var xs = a.list()
	xs = b.list()
	return xs.length()
}

fn main() Void {
	print(reassign(Box(Item(1, "a"), [1]), Box(Item(1, "b"), [1, 2])))
}
// expect-error: MS3000 38:5 cannot change `xs` in place: `f(b)` is not a call of a function or method by name, so its result is a value with no place behind it; call the function by name, or change the part through its owner
// expect-error: MS3000 52:9 cannot change `l` in place: `grid.first()` hands back the part it borrows inside a nullable or a result, and `l` is a value read out of that; change the part through its owner
