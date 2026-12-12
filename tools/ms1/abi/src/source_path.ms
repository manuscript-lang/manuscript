// How a fault trace names a source file; the runtime prints these names, so the
// compiler side that writes them (checker defaults and frame tables) shares this one
// function.

// Returns the path relative to a standard-library root (`src/stdlib/` in a
// checkout or `lib/ms/stdlib/` in an installed package), or `null` for
// non-stdlib paths.
fn stdlib_relative_path(norm &String) String? {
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
export fn display_source_file(path &String) String {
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
	for i in 0..bytes.length().to_int_wrapping() {
		if bytes.get(i.to_uint64_wrapping()) == 47 { last = i }
	}
	if last >= 0 and last + 1 < norm.length().to_int_wrapping() {
		return norm.slice((last + 1).to_uint64_wrapping(), norm.length())
	}

	return norm
}
