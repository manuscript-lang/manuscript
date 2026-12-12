// conform: tags=ownership,tier-core
// conform: phase=check
// While a `var` binding names a place (`var xs = b.items`, or a call that returns the
// address of a part), that place has one user: reading it through its owner is an
// error until the binding's last use, including in the statement of that last use and
// through a closure called meanwhile. A disjoint field of `var xs = b.items` (not of
// `b.list()`, which borrows all of `b`), a read before the binding and a `var` binding
// of a new value that holds borrows (`text.split`) stay readable.

type Box {
	items List[Int]
	other List[Int]
}

fn hold Box.list() &List[Int] {
	return self.items
}

fn read_while_named() UInt {
	var b = Box([1], [])
	var xs = b.items
	n := b.items.length()
	xs.append(2)
	return n
}

fn clone_while_named() UInt {
	var b = Box([1], [])
	var xs = b.list()
	c := b.clone()
	xs.append(2)
	return c.items.length()
}

fn disjoint_and_after() UInt {
	var b = Box([1], [])
	before := b.items.length()
	var xs = b.items
	other := b.other.length()
	xs.append(2)
	return before + other + b.items.length()
}

fn new_value_holding_borrows(text &String) UInt {
	var parts = text.split(",")
	whole := text.length()
	parts.append("x")
	return parts.length() + whole
}

fn read_in_last_use() Void {
	var b = Box([1], [])
	var xs = b.items
	xs.extend(b.items)
}

fn read_through_closure() UInt {
	var b = Box([1], [])
	count := fn() UInt { return b.items.length() }
	var xs = b.items
	n := count()
	xs.append(1)
	return n
}
