// conform: tags=ownership,tier-core
// conform: phase=check
// Mutable entry views (`var b = xs[0]`, `var b = m["k"]`) and mutable entry
// probes (`if var b = xs[0]?`, `if var b = m.get("k")`) borrow the container
// entry in place and must not be moved, stored, returned, or captured by an
// escaping closure without `.clone()`.

type Box {
	name String
}

fn bad_return_var_entry() Box {
	var xs = [Box(name: "A".repeat(120))]
	var b = xs[0]
	return b
}

fn bad_list_var_entry() List[Box] {
	var xs = [Box(name: "A".repeat(120))]
	var b = xs[0]
	return [b]
}

fn bad_closure_var_entry() fn() String {
	var xs = [Box(name: "A".repeat(120))]
	var b = xs[0]
	return fn() String {
		return b.name.clone()
	}
}

fn bad_return_if_var_probe() Box {
	var xs = [Box(name: "A".repeat(120))]
	if var b = xs[0]? {
		return b
	}
	return Box(name: "none")
}

fn bad_closure_if_var_probe() fn() String {
	var xs = [Box(name: "A".repeat(120))]
	if var b = xs[0]? {
		return fn() String {
			return b.name.clone()
		}
	}
	return fn() String {
		return "none"
	}
}

fn bad_return_if_var_map_get() Box {
	var m = {"k": Box(name: "A".repeat(120))}
	if var b = m.get("k") {
		return b
	}
	return Box(name: "none")
}
// expect-error: MS3000 15:12 `b` is a view of another value, not an owner, and cannot be moved here; take the owner with `move` (the caller moves it at its last use), or keep it a borrow and read it in place; `b.clone()` is the last resort
// expect-error: MS3000 21:13 `b` is a view of another value, not an owner, and cannot be moved here; take the owner with `move` (the caller moves it at its last use), or keep it a borrow and read it in place; `b.clone()` is the last resort
// expect-error: MS3000 27:12 this closure outlives the statement but captures `b`, which is borrowed, not owned; keep the closure local so it borrows, or take the parameter by `move`; bind `own := b.clone()` only as a last resort
// expect-error: MS3000 35:16 `b` is a view of another value, not an owner, and cannot be moved here; take the owner with `move` (the caller moves it at its last use), or keep it a borrow and read it in place; `b.clone()` is the last resort
// expect-error: MS3000 43:16 this closure outlives the statement but captures `b`, which is borrowed, not owned; keep the closure local so it borrows, or take the parameter by `move`; bind `own := b.clone()` only as a last resort
// expect-error: MS3000 55:16 `b` is a view of another value, not an owner, and cannot be moved here; take the owner with `move` (the caller moves it at its last use), or keep it a borrow and read it in place; `b.clone()` is the last resort
