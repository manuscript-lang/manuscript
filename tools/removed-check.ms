// ms: allow_effect std.console.write
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run

// Removed-spelling check (`make removed-check`): every spelling the language or
// standard library removed or renamed has a snippet in tests/checks/removed/. A snippet
// starts with
//   // removed: <the old spelling>
//   // use: <text the error must contain, naming the new spelling>
//   // fix: <text the file must contain after `ms check --only types --fix`>, or `none: <why>`
// and the check fails unless `ms check` rejects the snippet with an error that contains
// the
// `use` text, and `ms check --only types --fix` rewrites the snippet so the text appears and `ms check`
// passes. `none:` is for a removal no mechanical edit can carry. Add a snippet in the
// same change that removes or renames a spelling. MS names the ms to run (default
// .artifacts/build/ci/src/cli/ms). Usage: ms run tools/removed-check.ms
import (
	working_directory from "@std/os/env.ms",
	GlobOptions, glob, read_file, temporary, write_file from "@std/os/fs.ms",
	RunOptions, run from "@std/os/process.ms",
	seconds from "@std/time.ms",

	tool_ms from "./lib.ms",
)

// The text after `// <key>: ` on a header line, or empty.
fn header(source, key String) String {
	prefix := f"// {key}: "
	for line in source.lines() {
		if line.starts_with(prefix) {
			return line.slice(prefix.length(), line.length()).trim().clone()
		}
	}
	return ""
}

// The snippet without its header lines, so a header cannot satisfy a text check.
fn body(source String) String {
	var kept = List[String]()

	for line in source.lines() {
		if (
			line.starts_with("// removed: ")
			or line.starts_with("// use: ")
			or line.starts_with("// fix: ")
		) { continue }

		kept.append(line.clone())
	}

	return kept.join("\n")
}

// The problem with `--fix` on a removed spelling: it must rewrite `old` to `fixed`.
// Empty when it does.
fn fix_problem(ms, name, source, old, fixed String) String {
	scratch := temporary("ms-removed-").get()
	copy := f"{scratch.path()}/snippet.ms"
	void write_file(copy.clone(), body(source), replace: true).wait().get()

	applied := run(
		ms.clone(),
		["check", "--only", "types", "--fix", copy.clone()],
		RunOptions(timeout: seconds(60)),
	).wait().get()
	result := read_file(copy).wait().get().decode_utf8() or ""
	if applied.exit_code == 0 and result.contains(
		fixed
	) { return "" }

	return f"{name}: 'ms check --only types --fix' does not rewrite '{old}' to '{fixed}'"
}

// The problem with one removed-spelling fixture, or empty when it is right: the file
// must not check, its error must name the replacement, and its fix must apply.
fn problem(ms, name, path, source String) String {
	old := header(source, "removed")
	want := header(source, "use")
	fixed := header(source, "fix")
	if old == "" or want == "" or fixed == "" {
		return f"{name}: needs '// removed:', '// use:' and '// fix:' header lines"
	}

	out := run(
		ms.clone(),
		["check", "--only", "types", path.clone()],
		RunOptions(timeout: seconds(60)),
	).wait().get()
	text := out.stderr.decode_utf8() or ""
	none := fixed.starts_with("none:")
	if out.exit_code == 0 {
		return f"{name}: '{old}' is accepted; a removed spelling must be an error"
	}
	if none and fixed.slice(5, fixed.length()).trim() == "" {
		return f"{name}: 'fix: none:' needs a reason"
	}
	if not text.contains(want) {
		return f"{name}: the error for '{old}' does not name '{want}'"
	}
	if none { return "" }

	return fix_problem(ms, name, source, old, fixed)
}

fn main() Int {
	root := working_directory().get()
	ms := tool_ms(root.clone())
	var failing = 0
	var seen = 0

	for f in glob("tests/checks/removed", GlobOptions(patterns: ["*.ms"])).get_or([]) {
		path := f"{root}/tests/checks/removed/{f.path}"
		source := read_file(path.clone()).wait().get().decode_utf8() or ""
		seen += 1

		found := problem(ms, f.path, path, source)
		if found == "" { continue }

		print(found)
		failing += 1
	}

	print(f"checked {seen} removed spellings, {failing} failing")
	if seen == 0 or failing != 0 { return 1 }

	return 0
}
