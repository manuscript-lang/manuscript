// The name a fault trace shows for a function: without its module prefix, and without
// the marks the compiler adds (a stack-check body, a specialised copy, a generic
// instance, a vtable thunk's interface), and `<enclosing function>.closure` for a
// lambda.
import MOP_CLOSURE, MirFunc, is_iface_thunk from "./mir.ms"

export fn is_number(text String) Bool {
	if text.is_empty() { return false }

	for c in text.chars() {
		if not "0123456789".contains(c) { return false }
	}
	return true
}

// Whether `text` is `M<digits>_<digits>`, the mark of a generic instance.
fn is_instance_mark(text String) Bool {
	if not text.starts_with("M") { return false }

	parts := text.slice(1, text.length()).split("_")
	return parts.length() == 2 and is_number(parts[0]) and is_number(parts[1])
}

export fn display_fn_name(name String) String {
	var clean = name.clone()

	// A vtable thunk shows as its method.
	if is_iface_thunk(name) {
		clean = name.slice(0, name.last_index_of("__iface") or name.length())
	}

	if clean.starts_with("m") {
		sep := clean.index_of("__")
		if sep != null {
			clean = clean.slice(sep + 2, clean.length())
		}
	}

	// The code of a function that moved to `<name>.body` for its stack check is still
	// `<name>`.
	if clean.ends_with(".body") {
		clean = clean.slice(0, clean.length() - 5)
	}

	// A copy made for one closure argument is the function it copies.
	spec := clean.last_index_of(".spec") or -1
	if spec >= 0 and is_number(clean.slice(spec + 5, clean.length())) {
		clean = clean.slice(0, spec)
	}
	clean = clean.replace("__", ".")

	// A generic instance is the generic function.
	mark := clean.last_index_of(".M") or -1
	if mark >= 0 and is_instance_mark(clean.slice(mark + 1, clean.length())) {
		clean = clean.slice(0, mark)
	}
	return clean
}

// Sets `display` of each lambda to `<the function that builds it>.closure`, so a trace
// calls it what the source does. A lambda inside a lambda builds from the outer one,
// which the next pass has named; passes repeat until none renames, so nesting has no
// depth limit.
export fn name_closures(var funcs List[MirFunc]) Void {
	var renamed = true

	while renamed {
		renamed = false

		for c in 0..funcs.length() {
			var made = List[Int]()

			for blk in funcs[c].blocks {
				for id in blk.insts {
					i := id.to_int()
					if funcs[c].ops[i] != MOP_CLOSURE { continue }

					lam := funcs[c].a[i].to_int()
					if lam < funcs.length() and funcs[lam].name.starts_with("__lam_") {
						made.append(lam)
					}
				}
			}

			base := if funcs[c].display.is_empty() {
				display_fn_name(funcs[c].name)
			} else {
				funcs[c].display.clone()
			}

			for lam in made {
				if lam != c and funcs[lam].display != f"{base}.closure" {
					funcs[lam].display = f"{base}.closure"
					renamed = true
				}
			}
		}
	}
}

// Formats a source file path for fault traces: preserves `@std/...` prefixes
// (mapping embedded `/stdlib/...` paths to `@std/...`) and strips directory
// prefixes for user files.
export fn display_source_file(path String) String {
	if path.starts_with("@std/") { return path.clone() }

	norm := path.replace("\\", "/")
	std_idx := norm.index_of("/stdlib/")
	if std_idx != null {
		return f"@std/{norm.slice(std_idx + 8, norm.length())}"
	}

	var last = -1
	bytes := norm.view_bytes()
	for i in 0..bytes.length() {
		if bytes.get(i) == 47 { last = i }
	}
	if last >= 0 and last + 1 < norm.length() {
		return norm.slice(last + 1, norm.length())
	}

	return norm
}
