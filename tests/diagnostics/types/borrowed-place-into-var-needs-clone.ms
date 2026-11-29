// conform: tags=ownership,tier-core
// conform: phase=check
// A `var` or an assigned name owns its value: a piece of a borrowed list, a loop element, or a parameter needs `.clone()`.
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
// expect-error: MS3000 11:18 `p.name` belongs to `p`, so a new owner would get a hidden copy; write `p.name.clone()` to copy it
// expect-error: MS3000 18:19 `p.name` belongs to `p`, so a new owner would get a hidden copy; write `p.name.clone()` to copy it
// expect-error: MS3000 25:17 `ps[0]` belongs to `ps`, so a new owner would get a hidden copy; write `ps[0].clone()` to copy it
// expect-error: MS3000 31:11 `q.name` belongs to `q`, so a new owner would get a hidden copy; write `q.name.clone()` to copy it
