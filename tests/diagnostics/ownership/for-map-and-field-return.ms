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
// expect-error: MS3000 14:9 returned borrow outlives its owner; return an owned `.clone()` instead
// expect-error: MS3000 31:13 cannot move borrowed value `entry` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
