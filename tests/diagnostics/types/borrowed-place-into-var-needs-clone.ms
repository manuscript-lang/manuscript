// conform: tags=ownership,tier-core
// conform: phase=check
// A `var`, an assigned name or a constructor owns its value: a loop element, a
// parameter, a match payload of one, a piece of one, a name bound to a piece
// (`x := xs[0]`), or a view behind `or` needs `.clone()`. A record of plain fields
// copies as its bits.
type P {
	name String
}

fn last_name(ps &List[P]) String {
	var best = ""
	for p in ps {
		best = p.name
	}
	return best
}

fn first_name(ps &List[P]) String {
	for p in ps {
		var n = p.name
		return n
	}

	return ""
}

fn rename(ps &List[P]) Void {
	var first = ps[0]
	first.name = "z"
}

fn assigned(q &P) String {
	var n = ""
	n = q.name
	return n
}

fn local_owner() String {
	var ps = [P("a")]
	var first = ps[0]
	first.name = "z"
	return ps[0].name.clone()
}

fn whole_param(ps &List[P]) UInt {
	var mine = ps
	mine.append(P("b"))
	return mine.length()
}

fn whole_element(ps &List[P]) String {
	for p in ps {
		var mine = p
		mine.name = "z"
		return mine.name.clone()
	}

	return ""
}

type Point {
	x Float
}

fn plain_record(at &Point) Float {
	var moved = at
	moved.x += 1.0
	return moved.x
}

enum Shape {
	circle(r Float)
	named(label String)
}

type Box {
	s String
}

fn payload(s &Shape) Box {
	match s {
		named(label) => {
			var mine = label
			mine += "!"
			return Box(label)
		}
		circle(r) => return Box(f"{r}")
	}
}

type Holder {
	shape Shape
	items List[String]
}

fn field_payload(h &Holder) Box {
	match h.shape {
		named(label) => return Box(label)
		circle(r) => return Box(f"{r}")
	}
}

fn bound_element() Box {
	xs := ["a"]
	x := xs[0]
	return Box(x)
}

fn first_or(h &Holder) Box {
	return Box(h.items.first() or "none")
}
// expect-error: MS3000 14:9 cannot move borrowed value `p` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
// expect-error: MS3000 16:5 cannot return a borrowed value; call `.clone()` to return an owned copy, or mark the source parameter `hold`
// expect-error: MS3000 21:9 cannot mutate through a borrow of immutable `ps`; declare `ps` as `var` or pass `var`
// expect-error: MS3000 22:9 cannot return a borrowed value; call `.clone()` to return an owned copy, or mark the source parameter `hold`
// expect-error: MS3000 29:9 cannot move borrowed value `ps` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
// expect-error: MS3000 30:5 cannot mutate through a borrow of immutable `ps`; declare `ps` as `var` or pass `var`
// expect-error: MS3000 35:5 cannot move borrowed value `q` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
// expect-error: MS3000 36:5 cannot return a borrowed value; call `.clone()` to return an owned copy, or mark the source parameter `hold`
// expect-error: MS3000 47:9 cannot move borrowed value `ps` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
// expect-error: MS3000 48:10 cannot pass borrow of immutable `ps` to a `var` parameter; declare `ps` as `var` or pass `var`
// expect-error: MS3000 54:13 cannot move borrowed value `p` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
// expect-error: MS3000 55:9 cannot mutate through a borrow of immutable `ps`; declare `ps` as `var` or pass `var`
// expect-error: MS3000 84:17 cannot move borrowed value `label` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
// expect-error: MS3000 99:32 cannot move borrowed value `label` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
// expect-error: MS3000 107:12 cannot move borrowed value `x` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
// expect-error: MS3000 111:12 cannot move value borrowed from `h` into a new owner; call `.clone()` to copy it
