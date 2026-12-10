// conform: tags=ownership,tier-core
// conform: phase=run
// `var x = a.b` on a `var` owner is an exclusive borrow of the field: changes reach the owner (issue 8753).
type Item {
	n Int
	name String
}

type Box {
	a Item
	items List[Int]
	count Int
}

type Crate {
	box Box
}

fn bump(var xs &List[Int]) Void {
	xs.append(100)
}

fn param_owner(var b &Box) Void {
	var xs = b.items
	xs.append(2)

	var item = b.a
	item.name = "p"
}

fn var Crate.grow() Void {
	var xs = self.box.items
	xs.append(7)
}

fn each(f fn() Void) Void {
	f()
}

export fn main() Void {
	var b = Box(Item(1, "a"), [1], 0)
	var xs = b.items
	xs.append(5)
	bump(xs)
	print(b.items)

	var n = b.count
	n += 1
	print(b.count + n)
	param_owner(b)
	print(b.items)
	print(b.a.name)

	var c = Crate(Box(Item(1, "c"), [1], 0))
	var deep = c.box.items
	deep.append(3)
	c.grow()
	print(c.box.items)

	each(
		fn() Void {
			var ys = b.items
			ys.clear()
		}
	)

	print(b.items)

	var whole = b.items
	whole = [9, 9]
	print(whole.length())
	print(b.items)

	owned := Box(Item(1, "o"), [4], 0)
	var taken = owned.items
	taken.append(5)
	print(taken)
}
// expect-exit: 0
// expect-stdout: [1, 5, 100]
// expect-stdout: 1
// expect-stdout: [1, 5, 100, 2]
// expect-stdout: p
// expect-stdout: [1, 3, 7]
// expect-stdout: []
// expect-stdout: 2
// expect-stdout: [9, 9]
// expect-stdout: [4, 5]
