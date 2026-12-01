// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read

// Textual standard-library discovery (`src/stdlib/*.ms`).
import (
	environment from "@std/os/env.ms",
	canonicalize, exists from "@std/os/fs.ms",
	dirname, join, normalize, stem from "@std/os/path.ms",
)

fn existing_canon(path String) String? {
	if not exists(path).get_or(
		false
	) { return null }
	return canonicalize(path).get_or(normalize(path))
}

// Finds the textual stdlib root containing `bytes.ms` (`MS_STDLIB_DIR` or upward
// search).
export fn find_stdlib_root(start_dir String) String? {
	override := environment().get_or(Map[String, String]()).get("MS_STDLIB_DIR")
	if override != null and exists(join([override.clone(), "bytes.ms"])).get_or(false) {
		return existing_canon(override)
	}

	var cur = canonicalize(start_dir).get_or(normalize(start_dir))

	for _step in 0..32 {
		candidate := join([cur.clone(), "src", "stdlib"])
		if exists(join([candidate.clone(), "bytes.ms"])).get_or(false) {
			return existing_canon(candidate)
		}

		parent := dirname(cur)
		if parent == cur or parent.is_empty() { break }

		cur = parent
	}

	return null
}

// Resolves `@std/...` against `stdlib_root` (direct, `core/<file>`, or
// `<stem>/<file>`).
export fn resolve_stdlib_import(stdlib_root, spec String) String? {
	if not spec.starts_with("@std/") { return null }

	rel := spec.slice(5, spec.length())
	direct := existing_canon(normalize(join([stdlib_root.clone(), rel.clone()])))
	if direct != null { return direct }
	if rel.find_char(c => c == "/") != null { return null }

	in_core := existing_canon(
		normalize(join([stdlib_root.clone(), "core", rel.clone()]))
	)
	if in_core != null { return in_core }

	return existing_canon(normalize(join([stdlib_root.clone(), stem(rel), rel])))
}
