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

// Whether `text` is `M<digits>` or `M<digits>_<digits>...`, the mark of a generic
// instance.
fn is_instance_mark(text String) Bool {
	if not text.starts_with("M") { return false }

	parts := text.slice(1, text.length()).split("_")
	return not parts.is_empty() and parts.all(p => is_number(p))
}

// Whether `name` is a compiler-generated adapter wrapper (`__fnref_*` for function
// values, `__bm_*` for bound method values) that must not appear as its own frame in
// fault traces.
export fn is_trace_hidden_adapter(name String) Bool => (
	name.starts_with("__fnref_")
	or name.starts_with("__bm_")
)

export fn display_fn_name(name String) String {
	var clean = name.clone()

	// A vtable thunk shows as its method.
	if is_iface_thunk(name) {
		clean = name.slice(0, name.last_index_of("__iface") or name.length())
	}

	if clean.starts_with("m") {
		sep := clean.index_of("__")
		if sep != null and is_number(clean.slice(1, sep)) {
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

	// A generic instance is the generic function, whether the mark sits on the
	// function itself (`extract.M0`) or on its receiver (`Result.M0_1.map`).
	parts := clean.split(".")

	if parts.length() > 1 {
		var kept = [parts[0].clone()]
		for i in 1..parts.length() {
			if not is_instance_mark(parts[i]) {
				kept.append(parts[i].clone())
			}
		}
		clean = kept.join(".")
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

// Returns the path relative to a standard-library root (`src/stdlib/` in a
// checkout or `lib/ms/stdlib/` in an installed package), or `null` for
// non-stdlib paths.
fn stdlib_relative_path(norm String) String? {
	for prefix in ["src/stdlib/", "lib/ms/stdlib/"] {
		if norm.starts_with(prefix) {
			return norm.slice(prefix.length(), norm.length())
		}

		needle := f"/{prefix}"
		idx := norm.index_of(needle)
		if idx != null {
			return norm.slice(idx + needle.length(), norm.length())
		}
	}

	return null
}

// Formats a source file path for fault traces: preserves `@std/...` prefixes
// (mapping checkout `src/stdlib/...` and installed `lib/ms/stdlib/...` paths to
// `@std/...`, flattening the implicit prelude `core/` directory as
// `cmake/EmbedStdlib.cmake` bundles it) and strips directory prefixes for user
// files.
export fn display_source_file(path String) String {
	if path.starts_with("@std/core/") {
		return f"@std/{path.slice(10, path.length())}"
	}
	if path.starts_with("@std/") { return path.clone() }

	norm := path.replace("\\", "/")
	rel := stdlib_relative_path(norm)

	if rel != null {
		if rel.starts_with("core/") {
			return f"@std/{rel.slice(5, rel.length())}"
		}
		return f"@std/{rel}"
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
