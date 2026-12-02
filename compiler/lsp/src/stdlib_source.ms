// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read

// The source of a bundled module, for a `manuscript-stdlib:` document: the editor's
// text is not trusted, the module is what this executable ships.
import (
	working_directory from "@std/os/env.ms",
	read_file from "@std/os/fs.ms",

	find_stdlib_root, resolve_stdlib_import from "@project/stdlib.ms",
)

// A bundled module: the file it is read from and its text.
export type StandardSource {
	path, text String
}

export fn standard_library_source(module String) StandardSource? {
	root := find_stdlib_root(working_directory().get_or("."))
	if root == null { return null }

	path := resolve_stdlib_import(root, f"@std/{module}")
	if path == null { return null }

	text := read_file(path).wait()
	if text.is_error() { return null }

	source := text.get().into_string()
	if source == null { return null }

	return StandardSource(path: path.clone(), text: source.clone())
}
