// The name a fault trace shows for a function: without its module prefix, and without
// the marks the compiler adds (a stack-check body, a specialised copy, a generic
// instance, a vtable thunk's interface), and `<enclosing function>.closure` for a
// lambda.
import MOP_CLOSURE, MirFunc, is_iface_thunk from "./mir.ms"

export fn is_number(text &String) Bool {
	if text.is_empty() { return false }

	for c in text.chars() {
		if not "0123456789".contains(c) { return false }
	}
	return true
}

// Whether `text` is `M<digits>` or `M<digits>_<digits>...`, the mark of a generic
// instance.
fn is_instance_mark(text &String) Bool {
	if not text.starts_with("M") { return false }

	parts := text.slice(1, text.length()).split("_")
	return not parts.is_empty() and parts.all(p => is_number(p))
}

// Whether `name` is a compiler-generated adapter wrapper (`__fnref_*` for function
// values, `__bm_*` for bound method values) that must not appear as its own frame in
// fault traces.
export fn is_trace_hidden_adapter(name &String) Bool => (
	name.starts_with("__fnref_") or name.starts_with("__bm_")
)

// The compiler-made functions whose names end in a counter (the function count when a
// lambda was made, or a type index): a trace and a cache key show the kind alone, so a
// counter that moves when a function is added elsewhere changes neither.
COUNTED_FN_PREFIXES List[String] := [
	"__lam_", "__idrop_", "__icopy_", "__ibcopy_", "__itext_", "__default_"
]

export fn display_fn_name(name &String) String {
	for prefix in COUNTED_FN_PREFIXES {
		if not name.starts_with(prefix) { continue }

		// `.body` and `.spec<N>` follow the counter of a split or specialised copy.
		rest := name.slice(prefix.length(), name.length()).split(".")[0]
		if rest.split("_").all(p => is_number(p)) {
			return f".{prefix.slice(2, prefix.length() - 1)}"
		}
	}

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
	spec := (clean.last_index_of(".spec") or 18446744073709551615).to_int_wrapping()
	if (
		spec >= 0
		and is_number(clean.slice((spec + 5).to_uint64_wrapping(), clean.length()))
	) {
		clean = clean.slice(0, spec.to_uint64_wrapping())
	}
	clean = clean.replace("__", ".")

	// A generic instance is the generic function, whether the mark sits on the
	// function itself (`extract.M0`) or on its receiver (`Result.M0_1.map`).
	parts := clean.split(".")

	if parts.length() > 1 {
		var kept = [parts[0].clone()]
		for i in 1..parts.length().to_int_wrapping() {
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
export fn name_closures(var funcs &List[MirFunc]) Void {
	var renamed = true

	while renamed {
		renamed = false

		for c in 0..funcs.length().to_int_wrapping() {
			var made = List[Int]()

			for blk in funcs[c].blocks {
				for id in blk.insts {
					i := id.to_int()
					if funcs[c].ops[i] != MOP_CLOSURE { continue }

					lam := funcs[c].a[i].to_int()
					if (
						lam < funcs.length().to_int_wrapping()
						and funcs[lam].name.starts_with("__lam_")
					) {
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
