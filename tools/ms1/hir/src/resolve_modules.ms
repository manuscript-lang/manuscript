// Module name hints for unknown names and imports.
import (
	Checker from "./check_state.ms",
	is_prelude_type_name from "./resolve_prelude.ms",
	suggest_closest from "./suggest.ms",
)

// The module name below `@std/` without its package folder and extension: `net/http.ms`
// is `http`.
fn module_stem(name &String) String {
	path := if name.ends_with(".ms") {
		name.slice(0, name.length() - 3)
	} else {
		name.clone()
	}
	if path == "test/test" or path == "test/bench" { return after_last_slash(path) }

	for package in [
		"collections/", "concurrency/", "data/", "io/", "math/", "net/", "os/"
	] {
		if path.starts_with(package) {
			return path.slice(package.length(), path.length())
		}
	}
	return path
}

fn after_last_slash(text &String) String {
	at := text.last_index_of("/")
	if at == null { return text.clone() }

	return text.slice(at + 1, text.length())
}

// The bundled module a missing module path most likely meant: the same file under
// another folder, else the one whose stem is closest. `written` is the path below
// `@std/`.
fn suggest_module(cx &Checker, written &String) String? {
	names := cx.std_exports.modules.map(sm => sm.slice(5, sm.length()).clone())
	stems := names.map(n => module_stem(n))
	closest := suggest_closest(module_stem(written), stems)
	base := after_last_slash(written)
	for n in names {
		if after_last_slash(n) == base { return n.clone() }
	}
	if closest == null { return null }

	for n in names {
		if module_stem(n) == closest { return n.clone() }
	}
	return null
}

// What follows "unknown standard module" for a path no bundled module has, when `name`
// was imported from it: the module that fits it, else the one that exports `name`.
export fn unknown_module_hint(cx &Checker, spec, name &String) String {
	written := if spec.starts_with("@std/") {
		spec.slice(5, spec.length())
	} else {
		spec.clone()
	}
	chosen := suggest_module(cx, written)
	var fits = false
	if chosen != null {
		fits = (cx.std_exports.exported.get(f"@std/{chosen}") or Set[String]()).contains(
			name
		)
	}

	elsewhere := cx.std_exports.any_map.get(name)
	if not fits and elsewhere != null and not is_prelude_type_name(name) {
		return f"; {name} is exported by another standard module, so write: import {name} from \"{elsewhere}\""
	}
	if chosen != null { return f"; did you mean '@std/{chosen}'?" }

	return ""
}

export fn import_point(source &String) Int {
	bytes := source.view_bytes()
	n := bytes.length()
	var offset = 0
	var lines = 0

	while (
		offset + 1 < n.to_int_wrapping()
		and bytes.get(offset.to_uint64_wrapping()) == 47
		and bytes.get((offset + 1).to_uint64_wrapping()) == 47
	) {
		while (
			offset < n.to_int_wrapping()
			and bytes.get(offset.to_uint64_wrapping()) != 10
		) {
			offset += 1
		}
		if offset < n.to_int_wrapping() { offset += 1 }
		lines += 1
	}

	if (
		lines == 0 or offset >= n.to_int_wrapping()
		or bytes.get(offset.to_uint64_wrapping()) != 10
	) {
		return 0
	}

	while offset < n.to_int_wrapping() and bytes.get(
		offset.to_uint64_wrapping()
	) == 10 {
		offset += 1
	}
	return offset
}
