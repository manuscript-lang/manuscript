// conform: tags=ownership,tier-core
// conform: phase=check
// `for entry in m` borrows entries from the map, and returning a field of a
// borrowed loop variable must be rejected by ownership checking rather than
// failing during lowering.

type Box {
	name String
}

fn bad_return_map_entry() MapEntry[String, String] {
	m := {"k": "A".repeat(120)}
	for entry in m {
		return entry
	}
	return MapEntry(key: "none", value: "none")
}

fn bad_return_map_entry_value() String {
	m := {"k": "A".repeat(120)}
	for entry in m {
		return entry.value
	}
	return "none"
}

fn bad_append_map_entry_value() List[String] {
	m := {"k": "A".repeat(120)}
	var out = List[String]()
	for entry in m {
		out.append(entry.value)
	}
	return out
}

fn bad_closure_map_entry() fn() String {
	m := {"k": "A".repeat(120)}
	for entry in m {
		return fn() String {
			return entry.value.clone()
		}
	}
	return fn() String {
		return "none"
	}
}

fn bad_return_list_field() String {
	xs := [Box(name: "A".repeat(120))]
	for b in xs {
		return b.name
	}
	return f"{xs.length()}"
}
// expect-error: MS3000 14:16 `entry` is a view of another value, not an owner, and cannot be moved here; take the owner with `move` (the caller moves it at its last use), or keep it a borrow and read it in place; `entry.clone()` is the last resort
// expect-error: MS3000 22:22 `entry.value` belongs to `entry`, so a new owner would get a hidden copy; use it in place, or write `entry.value.clone()` only if a second owner is truly needed
// expect-error: MS3000 31:26 `entry.value` belongs to `entry`, so a new owner would get a hidden copy; use it in place, or write `entry.value.clone()` only if a second owner is truly needed
// expect-error: MS3000 39:16 this closure outlives the statement but captures `entry`, which is borrowed, not owned; keep the closure local so it borrows, or take the parameter by `move`; bind `own := entry.clone()` only as a last resort
// expect-error: MS3000 51:18 `b.name` belongs to `b`, so a new owner would get a hidden copy; use it in place, or write `b.name.clone()` only if a second owner is truly needed
