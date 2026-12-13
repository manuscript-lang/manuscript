// conform: tags=ownership,tier-core
// conform: phase=check
// A `var` bound to a call that returns `&T` names the part itself, so changing it
// changes the owner the call borrowed from. `var` propagates: the owner must be
// changeable where the binding is made, whether it is a parameter, a local or the
// receiver, and through a
// `var` argument as well as a method (issue 8750).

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

fn bump(var xs &List[Int]) Void {
	xs.append(1)
}

fn frozen_parameter(bx &Box) Void {
	var m = bx.pick()
	m.n += 5
}

fn frozen_local() Void {
	b := Box(Item(1, "a"), [1])
	var xs = b.list()
	xs.append(2)
	print(b.items)
}

fn Box.frozen_receiver() Void {
	var xs = self.list()
	xs.append(2)
}

fn frozen_chain(b &Box) Void {
	var xs = items_of(b)
	bump(xs)
}

fn allowed(var b &Box) Void {
	var xs = b.list()
	xs.append(2)
}

fn main() Void {
	var b = Box(Item(1, "a"), [1])
	allowed(b)
	print(b.items)
}
// expect-error: MS3000 37:5 cannot change `m` in place: it borrows a part of `bx` through `bx.pick()`, and parameter `bx` is not declared var; write `var bx &<Type>` in the signature
// expect-error: MS3000 43:5 cannot change `xs` in place: it borrows a part of `b` through `b.list()`, and `b` is an immutable binding; declare it `var b`
// expect-error: MS3000 49:5 cannot change `xs` in place: it borrows a part of `self` through `self.list()`, and this method does not change its receiver; write `fn var` in its declaration
// expect-error: MS3000 54:10 cannot change `xs` in place: it borrows a part of `b` through `items_of(b)`, and parameter `b` is not declared var; write `var b &<Type>` in the signature
