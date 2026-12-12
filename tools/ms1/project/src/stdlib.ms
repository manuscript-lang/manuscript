// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.system.read

// Textual standard-library discovery (`src/stdlib/*.ms`).
import (
	environment from "@std/os/env.ms",
	canonicalize, exists from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	Os, os, system_info from "@std/os/system.ms",
)

fn existing_canon(path &String) String? {
	if not exists(path).get_or(false) { return null }
	return canonicalize(path).get_or(lexical_path(path).normalize().text)
}

// Finds the textual stdlib root containing `bytes.ms` (`MS_STDLIB_DIR` or upward
// search).
export fn find_stdlib_root(start_dir &String) String? {
	override := environment().get_or(Map[String, String]()).get("MS_STDLIB_DIR")
	if (
		override != null
		and exists(
			lexical_path(override.clone()).join(["bytes.ms"]).text
		).get_or(false)
	) {
		return existing_canon(override)
	}

	var cur = canonicalize(start_dir).get_or(lexical_path(start_dir).normalize().text)

	for _step in 0..32 {
		candidate := lexical_path(cur.clone()).join(["src", "stdlib"]).text
		if exists(lexical_path(candidate.clone()).join(["bytes.ms"]).text).get_or(
			false
		) {
			return existing_canon(candidate)
		}

		parent := lexical_path(cur).dirname().text
		if parent == cur or parent.is_empty() { break }

		cur = parent
	}

	return null
}

// The module an import of `path` loads on this target: `name_<os>_<arch>.ms`,
// `name_<os>.ms`,
// `name_posix.ms` (Linux and macOS), then `name.ms` itself, whichever exists first.
export fn target_file(path &String) String {
	if not path.ends_with(".ms") { return path.clone() }

	stem := path.slice(0, path.length() - 3)

	host := match os() {
		Os.Linux => "linux"
		Os.Macos => "macos"
		Os.Windows => "windows"
		_ => ""
	}

	if host.is_empty() { return path.clone() }

	arch := system_info().architecture
	var names = [f"{host}_{arch}", host.clone()]
	if host != "windows" { names.append("posix") }

	for name in names {
		candidate := f"{stem}_{name}.ms"
		if exists(candidate.clone()).get_or(false) { return candidate }
	}

	return path.clone()
}

// Resolves `@std/...` against `stdlib_root` (direct, `core/<file>`, or
// `<stem>/<file>`).
export fn resolve_stdlib_import(stdlib_root, spec &String) String? {
	if not spec.starts_with("@std/") { return null }

	rel := spec.slice(5, spec.length())
	direct := existing_canon(target_file(
		lexical_path(
			lexical_path(stdlib_root.clone()).join([rel.clone()]).text
		).normalize().text
	))
	if direct != null { return direct }
	if rel.find_char(c => c == "/") != null { return null }

	in_core := existing_canon(
		lexical_path(
			lexical_path(stdlib_root.clone()).join(
				["core", rel.clone()]
			).text
		).normalize().text
	)
	if in_core != null { return in_core }

	return existing_canon(
		lexical_path(
			lexical_path(stdlib_root.clone()).join(
				[lexical_path(rel).stem(), rel]
			).text
		).normalize().text
	)
}
