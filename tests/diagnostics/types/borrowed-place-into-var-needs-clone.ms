// conform: tags=ownership,tier-core
// conform: phase=check
// A `var` or an assigned name owns its value: a loop element, a parameter, or a piece of one needs `.clone()`.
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
// expect-error: MS3000 12:18 `p.name` belongs to `p`, so a new owner would get a hidden copy; write `p.name.clone()` to copy it
// expect-error: MS3000 19:19 `p.name` belongs to `p`, so a new owner would get a hidden copy; write `p.name.clone()` to copy it
// expect-error: MS3000 26:17 `ps[0]` belongs to `ps`, so a new owner would get a hidden copy; write `ps[0].clone()` to copy it
// expect-error: MS3000 32:11 `q.name` belongs to `q`, so a new owner would get a hidden copy; write `q.name.clone()` to copy it
// expect-error: MS3000 44:16 `var mine` cannot take `ps`: the caller keeps it, and a `var` is a value of its own; copy it with `ps.clone()`, or change it in place through `ps`
// expect-error: MS3000 51:20 `var mine` cannot take `p`: the collection keeps it, and a `var` is a value of its own; copy it with `p.clone()`
