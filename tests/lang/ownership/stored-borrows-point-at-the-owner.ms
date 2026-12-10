// conform: tags=ownership,records,lists,maps,tier-core
// conform: phase=run
// conform: origin=design/proposals/stored-borrows-are-pointers.md
// A stored borrow (`&T` in a list, a field) is the address of the value its owner
// keeps: nothing is copied, and a change reaches the owner.
type Big {
	name String
	items List[Int]
}

type Holder {
	big &Big
}

enum Shape {
	Box(big Big)
	Empty
}

fn from_map() Void {
	var m = Map[String, Big]()
	m["a"] = Big("a", [1])

	var vs = m.values()
	vs[0].items.append(5)
	print(m["a"].items)

	own := m.values().clone()
	m["a"].items.append(6)
	print(own[0].items)
	print(m["a"].items)
}

fn from_loop() Void {
	var bigs = [Big("a", [1]), Big("b", [2])]
	var out List[&Big] = []
	var held List[Holder] = []
	for b in bigs {
		out.append(b)
	}
	out[1].items.append(7)
	print(bigs[1].items)
	for b in bigs {
		held.append(Holder(b))
	}
	print(held[0].big.name)
	print(held[1].big.items)
}

fn from_names() Void {
	bigs := [Big("a", [1]), Big("b", [2])]
	var out List[&Big] = []

	for i in 0..2 {
		part := bigs[i]
		same := part
		out.append(same)
	}

	owner := Big("c", [3])
	holder := Holder(owner)
	out.append(owner)
	out.append(holder.big)
	print(out[0].name + out[1].name + out[2].name + out[3].name)
}

fn from_match() Void {
	shapes := [Shape.Box(Big("a", [1])), Shape.Empty, Shape.Box(Big("b", [2]))]
	var out List[&Big] = []

	for shape in shapes {
		match shape {
			Box(big) => {
				out.append(big)
			}
			Empty => {
				print("empty")
			}
		}
	}

	maybe List[Big?] := [Big("x", [1]), null, Big("y", [2])]
	for item in maybe {
		if item != null {
			out.append(item)
		}
	}
	for big in out {
		print(big.name)
	}
}

fn from_numbers() Void {
	var count = 1
	var counts List[&Int] = [count]
	counts[0] += 4
	print(count)

	var n = Map[String, Int]()
	n["x"] = 1

	var ns = n.values()
	ns[0] += 4
	print(n["x"])
}

fn main() Void {
	from_map()
	from_loop()
	from_names()
	from_match()
	from_numbers()
}
// expect-exit: 0
// expect-stdout: [1, 5]
// expect-stdout: [1, 5]
// expect-stdout: [1, 5, 6]
// expect-stdout: [2, 7]
// expect-stdout: a
// expect-stdout: [2, 7]
// expect-stdout: abcc
// expect-stdout: empty
// expect-stdout: a
// expect-stdout: b
// expect-stdout: x
// expect-stdout: y
// expect-stdout: 1
// expect-stdout: 1
