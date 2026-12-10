// conform: tags=ownership,tier-core
// conform: phase=check
// A `var` bound to the `&` result of a call holds a borrowed value with no place behind
// it (issue 8691). Changing it in place is rejected, through a method, an interface
// operation, a function value, a `var` argument, a field store or an `if var` bind
// (issue 8752); assigning the variable anew stays legal.

type Item {
	n Int
	name String
}

type Box {
	a Item
	items List[Int]
}

interface Lister {
	hold fn list() &List[Int]
}

fn hold Box.pick() &Item {
	return self.a
}

fn hold Box.list() &List[Int] {
	return self.items
}

fn items_of(hold b Box) &List[Int] {
	return b.items
}

fn through_record(var bx Box) Void {
	var m = bx.pick()
	m.n += 5
}

fn through_interface(var l Lister) Void {
	var xs = l.list()
	xs.append(1)
}

fn through_value(var b Box, f fn(hold Box) &List[Int]) Void {
	var xs = f(b)
	xs.append(1)
}

fn bump(var xs List[Int]) Void {
	xs.append(1)
}

fn through_argument(var b Box) Void {
	var xs = items_of(b)
	bump(xs)
}

fn through_if(var grid List[Item]) Void {
	if var l = grid.first() {
		l.n += 7
	}
}

fn reassign(a, b Box) UInt {
	var xs = a.list()
	xs = b.list()
	return xs.length()
}

fn main() Void {
	print(reassign(Box(Item(1, "a"), [1]), Box(Item(1, "b"), [1, 2])))
}
// expect-error: MS3000 36:5 cannot change `m` in place: it holds the borrowed result of `bx.pick()`, a value with no place behind it; change the part through its owner
// expect-error: MS3000 41:5 cannot change `xs` in place: it holds the borrowed result of `l.list()`, a value with no place behind it; change the part through its owner
// expect-error: MS3000 46:5 cannot change `xs` in place: it holds the borrowed result of `f(b)`, a value with no place behind it; change the part through its owner
// expect-error: MS3000 55:10 cannot change `xs` in place: it holds the borrowed result of `items_of(b)`, a value with no place behind it; change the part through its owner
// expect-error: MS3000 60:9 cannot change `l` in place: it holds the borrowed result of `grid.first()`, a value with no place behind it; change the part through its owner
