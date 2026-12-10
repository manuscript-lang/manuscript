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
// expect-error: MS3000 111:24 `first` returns a reference into `h.items`, which this position would keep; use it in place, or `move` the owner instead
// expect-error: MS3000 14:18 `p.name` belongs to `p`, so a new owner would get a hidden copy; use it in place
// expect-error: MS3000 21:19 `p.name` belongs to `p`, so a new owner would get a hidden copy; use it in place
// expect-error: MS3000 29:17 `ps[0]` belongs to `ps`, so a new owner would get a hidden copy; use it in place
// expect-error: MS3000 35:11 `q.name` belongs to `q`, so a new owner would get a hidden copy; use it in place
// expect-error: MS3000 47:16 `var mine` cannot take `ps`: the caller keeps it, and a `var` is a value of its own; use `ps` in place, change it in place through `ps`
// expect-error: MS3000 54:20 `var mine` cannot take `p`: it is borrowed, and a `var` is a value of its own; use `p` in place
// expect-error: MS3000 84:24 `var mine` cannot take `label`: it is borrowed, and a `var` is a value of its own; use `label` in place
// expect-error: MS3000 86:24 `label` is a borrow, not an owner, so it cannot be passed where the callee takes its argument; write that parameter `&T` to read it in place, or make `label` a by-value parameter here
// expect-error: MS3000 99:36 `label` is a borrow, not an owner, so it cannot be passed where the callee takes its argument; write that parameter `&T` to read it in place, or make `label` a by-value parameter here
// expect-error: MS3000 107:16 `x` is a borrow, not an owner, so it cannot be passed where the callee takes its argument; write that parameter `&T` to read it in place, or make `x` a by-value parameter here
