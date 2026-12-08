// conform: tags=ownership,tier-core
// conform: phase=check
// A `var`, an assigned name or a constructor owns its value: a loop element, a parameter, a match payload
// of one, a piece of one, a name bound to a piece (`x := xs[0]`), or a view behind `or` needs `.clone()`.
// A record of plain fields copies as its bits.
type P {
	name String
}

fn last_name(ps List[P]) String {
	var best = ""
	for p in ps {
		best = p.name
	}
	return best
}

fn first_name(ps List[P]) String {
	for p in ps {
		var n = p.name
		return n
	}
	return ""
}

fn rename(ps List[P]) Void {
	var first = ps[0]
	first.name = "z"
}

fn assigned(q P) String {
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

fn whole_param(ps List[P]) Int {
	var mine = ps
	mine.append(P("b"))
	return mine.length()
}

fn whole_element(ps List[P]) String {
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

fn plain_record(at Point) Float {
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

fn payload(s Shape) Box {
	match s {
		named(label) => {
			var mine = label
			mine = mine + "!"
			return Box(label)
		}
		circle(r) => return Box(f"{r}")
	}
}

type Holder {
	shape Shape
	items List[String]
}

fn field_payload(h Holder) Box {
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

fn first_or(h Holder) Box {
	return Box(h.items.first() or "none")
}
// expect-error: MS3000 108:24 `first` returns a reference into `h.items`, which this position would keep; use it in place, `move` the owner instead, or store `.clone()` of it only as a last resort
// expect-error: MS3000 13:18 `p.name` belongs to `p`, so a new owner would get a hidden copy; use it in place, or write `p.name.clone()` only if a second owner is truly needed
// expect-error: MS3000 20:19 `p.name` belongs to `p`, so a new owner would get a hidden copy; use it in place, or write `p.name.clone()` only if a second owner is truly needed
// expect-error: MS3000 27:17 `ps[0]` belongs to `ps`, so a new owner would get a hidden copy; use it in place, or write `ps[0].clone()` only if a second owner is truly needed
// expect-error: MS3000 33:11 `q.name` belongs to `q`, so a new owner would get a hidden copy; use it in place, or write `q.name.clone()` only if a second owner is truly needed
// expect-error: MS3000 45:16 `var mine` cannot take `ps`: the caller keeps it, and a `var` is a value of its own; use `ps` in place, change it in place through `ps`, or copy it with `.clone()` as a last resort
// expect-error: MS3000 52:20 `var mine` cannot take `p`: it is borrowed, and a `var` is a value of its own; use `p` in place, or copy it with `.clone()` as a last resort
// expect-error: MS3000 81:24 `var mine` cannot take `label`: it is borrowed, and a `var` is a value of its own; use `label` in place, or copy it with `.clone()` as a last resort
// expect-error: MS3000 83:24 `label` is a view of another value, not an owner, and cannot be moved here; take the owner with `move` (the caller moves it at its last use), or keep it a borrow and read it in place; `label.clone()` is the last resort
// expect-error: MS3000 96:36 `label` is a view of another value, not an owner, and cannot be moved here; take the owner with `move` (the caller moves it at its last use), or keep it a borrow and read it in place; `label.clone()` is the last resort
// expect-error: MS3000 104:16 `x` is a view of another value, not an owner, and cannot be moved here; take the owner with `move` (the caller moves it at its last use), or keep it a borrow and read it in place; `x.clone()` is the last resort
